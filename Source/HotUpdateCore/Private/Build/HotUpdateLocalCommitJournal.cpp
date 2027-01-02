// Copyright czm. All Rights Reserved.

#include "Build/HotUpdateLocalCommitInternal.h"

#include "Containers/StringConv.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/SecureHash.h"
#include "Policies/CondensedJsonPrintPolicy.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "Snapshot/SourceSnapshotJson.h"

namespace HotUpdateLocal
{
	static constexpr int64 MaxJournal = 128 * 1024 * 1024;
	static constexpr const TCHAR* Phases[] = {
		TEXT("publishing"), TEXT("registering"), TEXT("registered"), TEXT("rollback"), TEXT("isolated"), TEXT("done")
	};

	FString FTransaction::Journal() const
	{
		return JournalDir / (Run + TEXT(".") + Digest + TEXT(".") + Phases[int32(Phase)] + TEXT(".json"));
	}

	static FString Render(const FTransaction& Tx)
	{
		auto Record = MakeShared<FJsonObject>();
		Record->SetNumberField(TEXT("schema"), 1);
		Record->SetStringField(TEXT("run"), Tx.Run);
		Record->SetStringField(TEXT("journalDirectory"), Tx.JournalDir);
		Record->SetStringField(TEXT("journalDirectoryId"), Tx.JournalDirId);
		Record->SetStringField(TEXT("version"), Tx.Version);
		Record->SetNumberField(TEXT("kind"), int32(Tx.Kind));
		Record->SetNumberField(TEXT("platform"), int32(Tx.Platform));
		Record->SetNumberField(TEXT("texture"), int32(Tx.Texture));
		Record->SetStringField(TEXT("original"), Tx.Original);
		Record->SetStringField(TEXT("candidate"), Tx.Candidate);
		Record->SetStringField(TEXT("outputRoot"), Tx.Outputs[0].Root);
		HotUpdateSnapshotJson::FArray Roots;
		for (const auto& Item : Tx.Outputs)
		{
			auto Root = MakeShared<FJsonObject>();
			Root->SetStringField(TEXT("stage"), Item.Stage);
			Root->SetStringField(TEXT("final"), Item.Final);
			Root->SetStringField(TEXT("parentId"), Item.ParentId);
			Root->SetStringField(TEXT("archiveId"), Item.HolderId);
			Root->SetStringField(TEXT("directoryId"), Item.Id);
			HotUpdateSnapshotJson::FArray Entries;
			for (const auto& File : Item.Entries)
			{
				auto Entry = MakeShared<FJsonObject>();
				Entry->SetStringField(TEXT("name"), File.Relative);
				Entry->SetStringField(TEXT("id"), File.Id);
				Entry->SetStringField(TEXT("size"), LexToString(File.Size));
				Entry->SetStringField(TEXT("sha1"), File.Hash);
				Entries.Add(MakeShared<FJsonValueObject>(Entry));
			}
			Root->SetArrayField(TEXT("entries"), MoveTemp(Entries));
			Roots.Add(MakeShared<FJsonValueObject>(Root));
		}
		Record->SetArrayField(TEXT("roots"), MoveTemp(Roots));
		FString Text;
		const auto Writer = TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Text);
		return FJsonSerializer::Serialize(Record, Writer) ? Text : FString();
	}

	static FString DigestOf(const FString& Text)
	{
		const FTCHARToUTF8 Bytes(*Text, Text.Len());
		if (Bytes.Length() == 0 || Bytes.Length() > MaxJournal) return {};
		return FSHA1::HashBuffer(Bytes.Get(), Bytes.Length()).ToString().ToLower();
	}

	static bool JournalDirectory(const FTransaction& Tx)
	{
		return Directory(Tx.JournalDir) && !Tx.JournalDirId.IsEmpty() && Identity(Tx.JournalDir, true) == Tx.JournalDirId;
	}

	static bool JournalMatches(const FTransaction& Tx, const FString& Path)
	{
		if (!JournalDirectory(Tx) || Tx.JournalId.IsEmpty() || Tx.JournalId != Identity(Path, false)) return false;
		const int64 Size = IFileManager::Get().FileSize(*Path);
		TArray<uint8> Bytes;
		return Size > 0 && Size <= MaxJournal && FFileHelper::LoadFileToArray(Bytes, *Path, FILEREAD_Silent)
			&& Bytes.Num() == Size && Tx.JournalId == Identity(Path, false)
			&& FSHA1::HashBuffer(Bytes.GetData(), Bytes.Num()).ToString().ToLower() == Tx.Digest;
	}

	bool VerifyJournal(const FTransaction& Tx, FDiagnostics& Out)
	{
		return JournalMatches(Tx, Tx.Journal())
			|| Error(Out, TEXT("CommitJournalChanged"), Tx.Journal(), TEXT("恢复记录或上级目录已变更，不能继续自动操作。"));
	}

	static bool FindPending(FTransaction& Tx);

	bool SavePending(FTransaction& Tx, FDiagnostics& Out)
	{
		FTransaction Current;
		Current.JournalDir = Tx.JournalDir;
		Current.JournalDirId = Tx.JournalDirId;
		if (!FindPending(Current) || !Current.Run.IsEmpty())
			return Error(Out, TEXT("CommitJournalChanged"), Tx.JournalDir, TEXT("暂存期间出现未处理的提交记录。"));
		const FString Text = Render(Tx);
		Tx.Digest = DigestOf(Text);
		const FString Temp = Tx.JournalDir / (Tx.Run + TEXT(".tmp"));
		// 只有 .publishing.json 已持久化且再次读回后，才允许首次目录改名。
		if (Tx.Digest.IsEmpty() || !JournalDirectory(Tx) || !Missing(Temp)
			|| !FFileHelper::SaveStringToFile(Text, *Temp, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM,
				&IFileManager::Get(), FILEWRITE_NoReplaceExisting)
			|| (Tx.JournalId = Identity(Temp, false)).IsEmpty() || !JournalMatches(Tx, Temp)
			|| !RenameExclusive(Temp, Tx.Journal(), Tx.JournalId, false))
		{
			return Error(Out, TEXT("CommitJournalFailed"), Temp, TEXT("无法独占保存并读回本轮提交记录，尚未改名输出。"));
		}
		return VerifyJournal(Tx, Out);
	}

	bool Advance(FTransaction& Tx, EPhase Next, FDiagnostics& Out)
	{
		if (!VerifyJournal(Tx, Out)) return false;
		const FString Old = Tx.Journal();
		const EPhase Previous = Tx.Phase;
		Tx.Phase = Next;
		if (!RenameExclusive(Old, Tx.Journal(), Tx.JournalId, false))
		{
			Tx.Phase = Previous;
			return Error(Out, TEXT("CommitJournalFailed"), Old, TEXT("无法推进提交阶段，保留原记录待恢复。"));
		}
		return VerifyJournal(Tx, Out);
	}

	static bool FindPending(FTransaction& Tx)
	{
		TArray<FString> Names;
		if (!JournalDirectory(Tx) || !ListDirectory(Tx.JournalDir, Names)) return false;
		for (const FString& Name : Names)
		{
			// .tmp 尚未授权改名；.done / .isolated 是终态证据，决不再次操作它们的目录。
			if (Name.EndsWith(TEXT(".tmp"))) continue;
			TArray<FString> Parts;
			FGuid Id;
			if (Name.ParseIntoArray(Parts, TEXT("."), false) != 4 || Parts[3] != TEXT("json")
				|| !FGuid::ParseExact(Parts[0], EGuidFormats::Digits, Id) || !Id.IsValid()
				|| !HotUpdateSnapshotJson::IsDigest(Parts[1])) return false;
			int32 Index = 0;
			while (Index < UE_ARRAY_COUNT(Phases) && Parts[2] != Phases[Index]) ++Index;
			if (Index == UE_ARRAY_COUNT(Phases)) return false;
			if (EPhase(Index) == EPhase::Isolated || EPhase(Index) == EPhase::Done) continue;
			if (!Tx.Run.IsEmpty()) return false; // 项目写权不允许两条未完成记录，不猜测先后关系。
			Tx.Run = Id.ToString(EGuidFormats::Digits);
			Tx.Digest = Parts[1];
			Tx.Phase = EPhase(Index);
			if (!Tx.Journal().Equals(Tx.JournalDir / Name, ESearchCase::CaseSensitive)) return false;
		}
		return true;
	}

	static bool ParseRecord(const FHotUpdateBuildPaths& Paths, FTransaction& Tx, FDiagnostics& Out)
	{
		using namespace HotUpdateSnapshotJson;
		const FString Path = Tx.Journal();
		Tx.JournalId = Identity(Path, false);
		FObject Obj;
		FString Hash, Root, Run, JournalDir, JournalDirId;
		int32 Schema, Kind, Platform, Texture;
		const FArray* Roots = nullptr;
		if (!JournalMatches(Tx, Path) || !Load(Path, Obj, &Hash) || Hash != Tx.Digest
			|| !Integer(*Obj, TEXT("schema"), Schema, 1, 1) || !String(*Obj, TEXT("run"), Run) || Run != Tx.Run
			|| !String(*Obj, TEXT("journalDirectory"), JournalDir) || !JournalDir.Equals(Tx.JournalDir, ESearchCase::CaseSensitive)
			|| !String(*Obj, TEXT("journalDirectoryId"), JournalDirId) || JournalDirId != Tx.JournalDirId
			|| !String(*Obj, TEXT("version"), Tx.Version) || !String(*Obj, TEXT("original"), Tx.Original)
			|| !String(*Obj, TEXT("candidate"), Tx.Candidate) || !String(*Obj, TEXT("outputRoot"), Root)
			|| FPaths::IsRelative(Root) || !Integer(*Obj, TEXT("kind"), Kind, 0, int32(EKind::Custom))
			|| !Integer(*Obj, TEXT("platform"), Platform, 0, int32(EHotUpdateBuildPlatform::Linux))
			|| !Integer(*Obj, TEXT("texture"), Texture, 0, int32(EHotUpdateBuildTextureFormat::Multi))
			|| !Obj->TryGetArrayField(TEXT("roots"), Roots)) return false;
		Tx.Kind = EKind(Kind);
		Tx.Platform = EHotUpdateBuildPlatform(Platform);
		Tx.Texture = EHotUpdateBuildTextureFormat(Texture);
		if (!Tx.Resolve(Paths, Root, Out) || Tx.Outputs.Num() != Roots->Num()
			|| !Tx.Outputs[0].Root.Equals(Root, ESearchCase::CaseSensitive)
			|| (Tx.Registers() ? Tx.Original.IsEmpty() || Tx.Candidate.IsEmpty() || Tx.Original == Tx.Candidate
				: !Tx.Original.IsEmpty() || !Tx.Candidate.IsEmpty() || Tx.Phase == EPhase::Registering || Tx.Phase == EPhase::Registered))
		{
			return false;
		}
		for (int32 I = 0; I < Roots->Num(); ++I)
		{
			auto& Output = Tx.Outputs[I];
			const auto* Row = AsObject((*Roots)[I]);
			if (!Row || !String(*Row, TEXT("parentId"), Output.ParentId) || !String(*Row, TEXT("archiveId"), Output.HolderId)
				|| !String(*Row, TEXT("directoryId"), Output.Id)) return false;
		}
		return true;
	}

	bool LoadPending(const FHotUpdateBuildPaths& Paths, FHotUpdateBuildWorkspace& Workspace,
		FTransaction& Tx, int32& FinalCount, FDiagnostics& Out)
	{
		Tx.JournalDir = Paths.GetBuildRootDir() / TEXT("LocalCommits");
		FinalCount = 0;
		if (Missing(Tx.JournalDir)) return true;
		Tx.JournalDirId = Identity(Tx.JournalDir, true);
		if (!FindPending(Tx) || (!Tx.Run.IsEmpty() && !ParseRecord(Paths, Tx, Out)))
		{
			return Error(Out, TEXT("InvalidCommitJournal"), Tx.JournalDir, TEXT("无法唯一确认待恢复的提交记录。"));
		}
		if (Tx.Run.IsEmpty()) return true;
		for (int32 I = 0; I < Tx.Outputs.Num(); ++I)
		{
			auto& Item = Tx.Outputs[I];
			if (!Workspace.LockOutput(Item.Root, Out)) return false;
			const bool bFinal = !Missing(Item.Final);
			if (!Capture(Item, bFinal, true, Out)) return false;
			if (bFinal && FinalCount++ != I)
			{
				return Error(Out, TEXT("CommitOwnershipUnknown"), Item.Final, TEXT("已改名的目录不是本轮提交顺序的前缀。"));
			}
		}
		// 重新构造完整记录而非信任磁盘中的路径清单；插入、删减、同大小替换、调包或跨项目复制均拒绝。
		if (DigestOf(Render(Tx)) != Tx.Digest)
		{
			return Error(Out, TEXT("CommitFilesChanged"), Tx.Journal(), TEXT("目录归属、路径或完整文件摘要与本轮记录不一致。"));
		}
		return VerifyJournal(Tx, Out);
	}
}
