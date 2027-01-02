// Copyright czm. All Rights Reserved.

#include "Snapshot/SourceSnapshotJson.h"
#include "Assets/SourcePaths.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/SecureHash.h"
#include "Policies/CondensedJsonPrintPolicy.h"
#include "Serialization/JsonWriter.h"

namespace HotUpdateSnapshotJson
{
	using EKind = EHotUpdateSourceKind;
	using EOrigin = EHotUpdateInputOrigin;
	using EExclusion = EHotUpdateInputExclusion;
	using ERelation = EHotUpdateSourceRelation;
	using FSnapshot = FHotUpdateSourceSnapshot;
	using FReadResult = FHotUpdateSnapshotReadResult;

	static constexpr int32 SchemaVersion = 1;
	static const TCHAR* const ExtensionName = TEXT("BuildInfo/SourceSnapshot.json");

	static FString SnapshotHash(const FSnapshot& Snapshot)
	{
		// 主清单摘要绑定基线；另以 B 的稳定序列检测删边、漏根、丢失排除等仍能解析的残缺扩展。
		const auto Bytes = Snapshot.MakeStableSequence();
		return FSHA1::HashBuffer(Bytes.GetData(), Bytes.Num()).ToString().ToLower();
	}

	static bool Encode(const FSnapshot& Snapshot, const FReadResult& Main, FString& Text)
	{
		if (!Snapshot.IsComplete() || Snapshot.Status != Main.Snapshot.Status
			|| Snapshot.Version != Main.Snapshot.Version || Snapshot.Platform != Main.Snapshot.Platform
			|| Snapshot.AssetFormat != Main.Snapshot.AssetFormat || Main.AssetFormat.IsEmpty()
			|| Snapshot.Diagnostics.ContainsByPredicate([](const auto& D) { return D.Severity == EHotUpdateDiagnosticSeverity::Error; }))
		{
			return false;
		}
		// 明确列出可共享字段，绝不序列化 LocalSourcePath、挂载目录或诊断原文。
		auto Writer = TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Text);
		Writer->WriteObjectStart();
		Writer->WriteValue(TEXT("schemaVersion"), SchemaVersion);
		Writer->WriteValue(TEXT("version"), Snapshot.Version);
		Writer->WriteValue(TEXT("platform"), Main.Platform);
		Writer->WriteValue(TEXT("textureFormat"), static_cast<int32>(Snapshot.TextureFormat));
		Writer->WriteValue(TEXT("assetFormat"), Main.AssetFormat);
		Writer->WriteValue(TEXT("fileManifestHash"), Main.FileManifestHash);
		Writer->WriteValue(TEXT("scopeDigest"), Snapshot.ScopeDigest);
		Writer->WriteValue(TEXT("snapshotHash"), SnapshotHash(Snapshot));
		Writer->WriteArrayStart(TEXT("entries"));
		for (const auto& Entry : Snapshot.Entries)
		{
			Writer->WriteObjectStart();
			Writer->WriteValue(TEXT("key"), Entry.Key);
			Writer->WriteValue(TEXT("kind"), static_cast<int32>(Entry.Kind));
			Writer->WriteValue(TEXT("sourceHash"), Entry.SourceHash);
			Writer->WriteValue(TEXT("sourceBytes"), Entry.SourceBytes);
			Writer->WriteValue(TEXT("classPath"), Entry.ClassPath);
			Writer->WriteValue(TEXT("dependenciesComplete"), Entry.bDependenciesComplete);
			Writer->WriteValue(TEXT("selectionKnown"), Entry.bSelectionKnown);
			Writer->WriteValue(TEXT("plannedChunk"), Entry.Placement.PlannedChunk);
			Writer->WriteValue(TEXT("verifiedChunk"), Entry.Placement.VerifiedChunk);
			Writer->WriteArrayStart(TEXT("selectionReasons"));
			for (const auto& Reason : Entry.SelectionReasons)
			{
				Writer->WriteObjectStart();
				Writer->WriteValue(TEXT("origin"), static_cast<int32>(Reason.Origin));
				Writer->WriteValue(TEXT("rule"), Reason.Rule);
				Writer->WriteObjectEnd();
			}
			Writer->WriteArrayEnd();
			Writer->WriteObjectEnd();
		}
		Writer->WriteArrayEnd();
		Writer->WriteArrayStart(TEXT("traversalOnly"));
		for (const auto& Node : Snapshot.TraversalOnly)
		{
			Writer->WriteObjectStart();
			Writer->WriteValue(TEXT("key"), Node.Key);
			Writer->WriteValue(TEXT("dependenciesComplete"), Node.bDependenciesComplete);
			Writer->WriteObjectEnd();
		}
		Writer->WriteArrayEnd();
		Writer->WriteArrayStart(TEXT("exclusions"));
		for (const auto& Exclusion : Snapshot.Exclusions)
		{
			Writer->WriteObjectStart();
			Writer->WriteValue(TEXT("key"), Exclusion.PackageName);
			Writer->WriteValue(TEXT("reason"), static_cast<int32>(Exclusion.Reason));
			Writer->WriteValue(TEXT("rule"), Exclusion.Rule);
			Writer->WriteObjectEnd();
		}
		Writer->WriteArrayEnd();
		Writer->WriteArrayStart(TEXT("edges"));
		const auto WriteEdges = [&](const auto& Nodes)
		{
			for (const auto& Node : Nodes)
			{
				for (const auto& Edge : Node.DirectDependencies)
				{
					Writer->WriteObjectStart();
					Writer->WriteValue(TEXT("source"), Node.Key);
					Writer->WriteValue(TEXT("target"), Edge.TargetKey);
					Writer->WriteValue(TEXT("relation"), static_cast<int32>(Edge.Relation));
					Writer->WriteObjectEnd();
				}
			}
		};
		WriteEdges(Snapshot.Entries);
		WriteEdges(Snapshot.TraversalOnly);
		Writer->WriteArrayEnd();
		Writer->WriteObjectEnd();
		return Writer->Close();
	}

	static bool Matches(const FJsonObject& Object, const TCHAR* Field, const FString& Expected)
	{
		FString Value;
		return String(Object, Field, Value) && Value.Equals(Expected, ESearchCase::CaseSensitive);
	}

	static bool IsTrue(const FJsonObject& Object, const TCHAR* Field)
	{
		bool Value;
		return Object.HasTypedField<EJson::Boolean>(Field) && Object.TryGetBoolField(Field, Value) && Value;
	}

	static bool Package(FString Name)
	{
		return IsPortablePath(Name) && HotUpdateSnapshot::NormalizePackage(Name);
	}

	static bool IsDirectoryRule(const FString& Key, const FString& Rule)
	{
		return IsPortablePath(Rule) && Rule.StartsWith(TEXT("/")) && Key.StartsWith(Rule + TEXT("/"));
	}

	static bool ReadReason(const FJsonObject& Object, const FHotUpdateSourceEntry& Entry, FHotUpdateInputReason& Reason)
	{
		int32 Origin;
		if (!Integer(Object, TEXT("origin"), Origin, 0, static_cast<int32>(EOrigin::Collected))
			|| !String(Object, TEXT("rule"), Reason.Rule))
		{
			return false;
		}
		Reason.Origin = static_cast<EOrigin>(Origin);
		switch (Reason.Origin)
		{
		case EOrigin::Explicit:
		case EOrigin::Collected:
			return Reason.Rule.IsEmpty();
		case EOrigin::MapsToCook:
			return Entry.Kind == EKind::Package && Reason.Rule == Entry.Key;
		case EOrigin::StageAsUFS:
			return Entry.Kind == EKind::UFS && IsDirectoryRule(Entry.Key, Reason.Rule);
		case EOrigin::AlwaysCook:
		case EOrigin::AdditionalDirectory:
			return Entry.Kind == EKind::Package && IsDirectoryRule(Entry.Key, Reason.Rule);
		default:
			return false;
		}
	}

	static bool RestoreEntry(const FJsonObject& Object, FHotUpdateSourceEntry& Entry)
	{
		const FArray* Reasons;
		int32 Kind;
		int64 Size;
		if (!Matches(Object, TEXT("key"), Entry.Key) || !Integer(Object, TEXT("kind"), Kind)
			|| Kind != static_cast<int32>(Entry.Kind) || !IsDigest(Entry.SourceHash)
			|| !Matches(Object, TEXT("sourceHash"), Entry.SourceHash)
			|| !Integer(Object, TEXT("sourceBytes"), Size) || Size != Entry.SourceBytes
			|| !String(Object, TEXT("classPath"), Entry.ClassPath)
			|| !IsTrue(Object, TEXT("dependenciesComplete")) || !IsTrue(Object, TEXT("selectionKnown"))
			|| !Integer(Object, TEXT("plannedChunk"), Entry.Placement.PlannedChunk, INDEX_NONE)
			|| !Integer(Object, TEXT("verifiedChunk"), Entry.Placement.VerifiedChunk, INDEX_NONE)
			|| !Object.TryGetArrayField(TEXT("selectionReasons"), Reasons))
		{
			return false;
		}
		if (Entry.Kind == EKind::UFS)
		{
			if (!Entry.ClassPath.IsEmpty() || !Entry.Key.StartsWith(TEXT("/Game/")))
			{
				return false;
			}
		}
		else if (!Package(Entry.Key) || (!Entry.ClassPath.IsEmpty()
			&& (!IsPortablePath(Entry.ClassPath) || !Entry.ClassPath.StartsWith(TEXT("/")))))
		{
			return false;
		}
		for (const auto& Value : *Reasons)
		{
			const auto* Item = AsObject(Value);
			FHotUpdateInputReason Reason;
			if (!Item || !ReadReason(*Item, Entry, Reason) || Entry.SelectionReasons.Contains(Reason))
			{
				return false;
			}
			Entry.SelectionReasons.Add(MoveTemp(Reason));
		}
		Entry.bSelectionKnown = Entry.bDependenciesComplete = true;
		return true;
	}

	static bool ReadExclusion(const FJsonObject& Object, FHotUpdateExcludedInput& Item)
	{
		int32 Reason;
		if (!String(Object, TEXT("key"), Item.PackageName) || !Package(Item.PackageName)
			|| !Integer(Object, TEXT("reason"), Reason, 0, static_cast<int32>(EExclusion::External))
			|| !String(Object, TEXT("rule"), Item.Rule))
		{
			return false;
		}
		Item.Reason = static_cast<EExclusion>(Reason);
		if (Item.Reason == EExclusion::EditorContent)
		{
			return Item.Rule == TEXT("bSkipEditorContent");
		}
		return Item.Reason == EExclusion::NeverCook ? IsDirectoryRule(Item.PackageName, Item.Rule) : Item.Rule.IsEmpty();
	}

	static bool ReadEdges(const FArray& Edges, FSnapshot& Snapshot)
	{
		// 两个节点数组此时均已固定。UFS 不是依赖边起点；缺失/未展开的目标只保留直接引用。
		TMap<FString, FHotUpdateSourceNode*> Sources;
		for (auto& Entry : Snapshot.Entries)
		{
			Sources.Add(Entry.Key, Entry.Kind == EKind::Package ? &Entry : nullptr);
		}
		for (auto& Node : Snapshot.TraversalOnly)
		{
			if (Sources.Contains(Node.Key))
			{
				return false;
			}
			Sources.Add(Node.Key, &Node);
		}
		for (const auto& Value : Edges)
		{
			const auto* Object = AsObject(Value);
			FString Source;
			FHotUpdateSourceDependency Edge;
			int32 Relation;
			if (!Object || !String(*Object, TEXT("source"), Source)
				|| !String(*Object, TEXT("target"), Edge.TargetKey) || !Package(Edge.TargetKey)
				|| !Integer(*Object, TEXT("relation"), Relation, 0, static_cast<int32>(ERelation::Soft)))
			{
				return false;
			}
			auto* Node = Sources.FindRef(Source);
			if (!Node || !Node->Key.Equals(Source, ESearchCase::CaseSensitive))
			{
				return false;
			}
			Edge.Relation = static_cast<ERelation>(Relation);
			if (!Node->DirectDependencies.IsEmpty())
			{
				const auto& Previous = Node->DirectDependencies.Last();
				const int32 Order = Previous.TargetKey.Compare(Edge.TargetKey, ESearchCase::CaseSensitive);
				if (Order > 0 || (Order == 0 && Previous.Relation >= Edge.Relation))
				{
					return false;
				}
			}
			Node->DirectDependencies.Add(MoveTemp(Edge));
		}
		return true;
	}

	static bool Decode(const FJsonObject& Root, const FReadResult& Main, FSnapshot& Candidate)
	{
		int32 Schema;
		int32 Texture;
		FString Scope;
		const FArray *Entries, *Traversal, *Exclusions, *Edges;
		if (!Main.Manifest || Main.AssetFormat.IsEmpty() || Main.Snapshot.Entries.IsEmpty()
			|| !Integer(Root, TEXT("schemaVersion"), Schema) || Schema != SchemaVersion
			|| !Matches(Root, TEXT("version"), Main.Snapshot.Version) || !Matches(Root, TEXT("platform"), Main.Platform)
			|| !Integer(Root, TEXT("textureFormat"), Texture, 0, static_cast<int32>(EHotUpdateBuildTextureFormat::Multi))
			|| !Matches(Root, TEXT("assetFormat"), Main.AssetFormat)
			|| !Matches(Root, TEXT("fileManifestHash"), Main.FileManifestHash)
			|| !String(Root, TEXT("scopeDigest"), Scope) || !IsDigest(Scope)
			|| !Root.TryGetArrayField(TEXT("entries"), Entries) || Entries->Num() != Main.Snapshot.Entries.Num()
			|| !Root.TryGetArrayField(TEXT("traversalOnly"), Traversal)
			|| !Root.TryGetArrayField(TEXT("exclusions"), Exclusions)
			|| !Root.TryGetArrayField(TEXT("edges"), Edges))
		{
			return false;
		}
		Candidate = Main.Snapshot;
		Candidate.TextureFormat = static_cast<EHotUpdateBuildTextureFormat>(Texture);
		Candidate.ScopeDigest = MoveTemp(Scope);
		for (int32 Index = 0; Index < Entries->Num(); ++Index)
		{
			const auto* Entry = AsObject((*Entries)[Index]);
			if (!Entry || !RestoreEntry(*Entry, Candidate.Entries[Index]))
			{
				return false;
			}
		}
		for (const auto& Value : *Traversal)
		{
			const auto* Object = AsObject(Value);
			auto& Node = Candidate.TraversalOnly.AddDefaulted_GetRef();
			if (!Object || !String(*Object, TEXT("key"), Node.Key) || !Package(Node.Key)
				|| !IsTrue(*Object, TEXT("dependenciesComplete")))
			{
				return false;
			}
			Node.bDependenciesComplete = true;
		}
		for (const auto& Value : *Exclusions)
		{
			const auto* Object = AsObject(Value);
			if (!Object || !ReadExclusion(*Object, Candidate.Exclusions.AddDefaulted_GetRef()))
			{
				return false;
			}
		}
		return ReadEdges(*Edges, Candidate) && Matches(Root, TEXT("snapshotHash"), SnapshotHash(Candidate));
	}

	void ReadExtension(const FString& FileManifestPath, FReadResult& Result)
	{
		const FString Path = FPaths::GetPath(FileManifestPath) / ExtensionName;
		if (!IFileManager::Get().FileExists(*Path))
		{
			return;
		}
		FObject Root;
		FSnapshot Candidate;
		if (Load(Path, Root) && Decode(*Root, Result, Candidate))
		{
			Result.Snapshot = MoveTemp(Candidate);
			Result.bUsedExtension = true;
			return;
		}
		Result.Diagnostics.Add({ TEXT("InvalidSnapshotExtension"), EHotUpdateDiagnosticSeverity::Warning,
			TEXT("ReadSourceSnapshot"), TEXT("BuildInfo/SourceSnapshot.json"),
			TEXT("历史扩展无效、版本不支持或与基线不符，已回退到原始源记录。"), TEXT("历史选择和依赖关系未知。") });
	}

	static bool IsTestDirectory(const FString& Directory)
	{
		auto& Files = IFileManager::Get();
		const FString Saved = FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir());
		if (!FPaths::IsUnderDirectory(Directory, Saved) || !Files.DirectoryExists(*Directory))
		{
			return false;
		}
		// 不接受通过链接把自动化目录、运行目录或 BuildInfo 重定向到版本库。
		for (FString Path = Directory / TEXT("BuildInfo"); FPaths::IsUnderDirectory(Path, Saved); Path = FPaths::GetPath(Path))
		{
			if (Files.IsSymlink(*Path))
			{
				return false;
			}
		}
		return !Files.IsSymlink(*Saved) && !Files.IsSymlink(*(Directory / TEXT("filemanifest.json")))
			&& !Files.IsSymlink(*(Directory / ExtensionName));
	}
}

FString FHotUpdateSourceSnapshotReader::GetTestDirectory(const FGuid& RunId)
{
	return RunId.IsValid() ? FPaths::ConvertRelativePathToFull(FPaths::AutomationTransientDir()
		/ TEXT("HotUpdateSnapshot") / RunId.ToString(EGuidFormats::Digits)) : FString();
}

bool FHotUpdateSourceSnapshotReader::WriteTestExtension(const FGuid& RunId, const FHotUpdateSourceSnapshot& Snapshot,
	FString& OutError)
{
	using namespace HotUpdateSnapshotJson;
	OutError.Reset();
	const FString Directory = GetTestDirectory(RunId);
	if (Directory.IsEmpty() || !IsTestDirectory(Directory))
	{
		OutError = TEXT("请先准备独立运行目录和基准清单副本。");
		return false;
	}
	FHotUpdateSnapshotReadOptions Options;
	Options.Mode = EHotUpdateSnapshotReadMode::Build;
	Options.bReadExtension = false;
	const auto Main = Read(Directory / TEXT("filemanifest.json"), Options);
	FString Text;
	FObject Root;
	FSnapshot Candidate;
	if (!Main.bSuccess || !Encode(Snapshot, Main, Text) || !Parse(Text, Root) || !Decode(*Root, Main, Candidate)
		|| Candidate.MakeStableSequence() != Snapshot.MakeStableSequence())
	{
		OutError = TEXT("清单或快照无效，或与测试基线不一致。");
		return false;
	}
	auto& Files = IFileManager::Get();
	const FString Path = Directory / ExtensionName;
	if (Files.FileExists(*Path) || !Files.MakeDirectory(*FPaths::GetPath(Path), false) || !IsTestDirectory(Directory)
		|| !FFileHelper::SaveStringToFile(Text, *Path, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM,
			&Files, FILEWRITE_NoReplaceExisting))
	{
		OutError = TEXT("测试扩展已存在或无法安全新建。");
		return false;
	}
	return true;
}
