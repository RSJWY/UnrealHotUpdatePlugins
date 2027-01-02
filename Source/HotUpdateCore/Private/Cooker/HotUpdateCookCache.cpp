// Copyright czm. All Rights Reserved.

#include "Cooker/HotUpdateCooker.h"
#include "Cooker/HotUpdateCookerInternal.h"
#include "Containers/StringConv.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Guid.h"
#include "Misc/Paths.h"
#include "Misc/SecureHash.h"
#include "Policies/CondensedJsonPrintPolicy.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "Snapshot/SourceFileReader.h"
#include "Snapshot/SourceSnapshotJson.h"
#include <filesystem>

namespace HotUpdateCook
{
	static std::filesystem::path Native(const FString& Path)
	{
#if PLATFORM_WINDOWS
		return std::filesystem::path(*Path);
#else
		return std::filesystem::path(TCHAR_TO_UTF8(*Path));
#endif
	}

	bool GetWriteTime(const FString& Path, int64& Time)
	{
		// Windows 上 UE 的 GetStatData 将时间截断到秒，无法区分同秒的两次写入。
		std::error_code Failure;
		const auto File = Native(Path);
		if (!std::filesystem::is_regular_file(std::filesystem::symlink_status(File, Failure)) || Failure) return false;
		Time = std::filesystem::last_write_time(File, Failure).time_since_epoch().count();
		return !Failure;
	}

	static const TCHAR* FormatName(EFormat Format)
	{
		return Format == EFormat::IoStore ? TEXT("IoStore") : TEXT("Pak");
	}

	static FString Json(const TSharedRef<FJsonObject>& Value)
	{
		FString Text;
		const auto Writer = TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Text);
		return FJsonSerializer::Serialize(Value, Writer) ? Text : FString();
	}

	static FString HashText(const FString& Text)
	{
		const FTCHARToUTF8 Bytes(*Text, Text.Len());
		return FSHA1::HashBuffer(Bytes.Get(), Bytes.Length()).ToString().ToLower();
	}

	FString HashSnapshot(const FHotUpdateSourceSnapshot& Snapshot)
	{
		const auto Bytes = Snapshot.MakeStableSequence();
		return FSHA1::HashBuffer(Bytes.GetData(), Bytes.Num()).ToString().ToLower();
	}

	static TSharedRef<FJsonValue> FileRecord(const FString& Key, int64 Size, const FString& Hash, const FString& Path = {},
		int64 Time = 0)
	{
		const auto File = MakeShared<FJsonObject>();
		File->SetStringField(TEXT("key"), Key);
		if (!Path.IsEmpty())
		{
			File->SetStringField(TEXT("path"), Path);
			File->SetStringField(TEXT("writeTime"), LexToString(Time));
		}
		File->SetStringField(TEXT("size"), LexToString(Size));
		File->SetStringField(TEXT("hash"), Hash);
		return MakeShared<FJsonValueObject>(File);
	}

	static bool ReadStable(FHotUpdateSourceSnapshot& Files, const FHotUpdateSnapshotControl& Control,
		FHotUpdateCookResult& Out)
	{
		HotUpdateSnapshot::FSourceFileReader Reader;
		if (Reader.ReadFiles(Files, Control))
		{
			Files.Status = EHotUpdateInputStatus::Ready;
			return true;
		}
		Out.Diagnostics.Append(MoveTemp(Files.Diagnostics));
		return false;
	}

	TSharedPtr<FJsonObject> ReadInputs(const FHotUpdateCookEnvironment& Env, const FHotUpdateCookRequest& Request,
		const FHotUpdateSnapshotControl& Control, FHotUpdateCookResult& Out)
	{
		FHotUpdateSourceSnapshot Sources;
		Sources.Entries = Request.Packages;
		if (!ReadStable(Sources, Control, Out)) return {};
		for (int32 Index = 0; Index < Sources.Entries.Num(); ++Index)
		{
			auto& Entry = Sources.Entries[Index];
			const auto& Expected = Request.Packages[Index];
			if (Entry.SourceBytes <= 0 || (Expected.SourceBytes >= 0 && Expected.SourceBytes != Entry.SourceBytes)
				|| (!Expected.SourceHash.IsEmpty() && Expected.SourceHash != Entry.SourceHash))
			{
				Error(Out, TEXT("CookInputMismatch"), Entry.Key, TEXT("包的源文件与冻结的快照不符。"));
				return {};
			}
			Entry.DirectDependencies.Sort([](const auto& A, const auto& B)
			{
				const int32 Order = A.TargetKey.Compare(B.TargetKey, ESearchCase::CaseSensitive);
				return Order != 0 ? Order < 0 : A.Relation < B.Relation;
			});
		}
		Sources.Entries.Sort([](const auto& A, const auto& B) { return A.Key.Compare(B.Key, ESearchCase::CaseSensitive) < 0; });

		// 每次重枚举，新增/移除 INI 同样会使缓存失效。读取文件，不访问 GConfig 或打包设置对象。
		FHotUpdateSourceSnapshot Settings;
		const FString Project = FPaths::GetPath(Env.ProjectFile);
		TArray<FString> Paths;
		IFileManager::Get().FindFilesRecursive(Paths, *(Project / TEXT("Config")), TEXT("*.ini"), true, false);
		Paths.Add(Env.ProjectFile);
		Paths.Sort([](const auto& A, const auto& B) { return A.Compare(B, ESearchCase::CaseSensitive) < 0; });
		for (const auto& Path : Paths)
		{
			auto& Entry = Settings.Entries.AddDefaulted_GetRef();
			Entry.Key = Path.RightChop(Project.Len() + 1);
			Entry.LocalSourcePath = Path;
		}
		if (!ReadStable(Settings, Control, Out)) return {};

		const auto Inputs = MakeShared<FJsonObject>();
		Inputs->SetStringField(TEXT("platform"), FHotUpdateBuildPaths::GetPlatformDirName(Request.Platform));
		FString Texture = FHotUpdateBuildPaths::GetPlatformDirName(EPlatform::Android, Request.TextureFormat);
		if (!Texture.RemoveFromStart(TEXT("Android_"))) Texture = TEXT("Multi");
		Inputs->SetStringField(TEXT("texture"), Texture);
		Inputs->SetStringField(TEXT("engine"), Env.EngineVersion);
		Inputs->SetStringField(TEXT("assetFormat"), FormatName(Request.Format));
		Inputs->SetStringField(TEXT("settingsDigest"), HashSnapshot(Settings));
		Inputs->SetStringField(TEXT("optionsDigest"), HashText(Env.BuildOptionsDigest));
		Inputs->SetStringField(TEXT("cookInputDigest"), Request.CookInputDigest);
		Inputs->SetStringField(TEXT("sourcesAndDependenciesDigest"), HashSnapshot(Sources));
		TArray<TSharedPtr<FJsonValue>> Records;
		for (const auto& Entry : Sources.Entries)
		{
			Records.Add(FileRecord(Entry.Key, Entry.SourceBytes, Entry.SourceHash));
		}
		Inputs->SetArrayField(TEXT("sources"), MoveTemp(Records));
		TArray<FString> Required = Request.RequiredCookOutputs;
		Required.Sort();
		TArray<TSharedPtr<FJsonValue>> Keys;
		for (const auto& Key : Required) Keys.Add(MakeShared<FJsonValueString>(Key));
		Inputs->SetArrayField(TEXT("required"), MoveTemp(Keys));
		Inputs->SetStringField(TEXT("fingerprint"), HashText(Json(Inputs)));
		return Inputs;
	}

	static bool MatchesBytes(const FString& Path, const FString& Text)
	{
		const FTCHARToUTF8 Bytes(*Text, Text.Len());
		TArray<uint8> Stored;
		return IFileManager::Get().FileSize(*Path) == Bytes.Length()
			&& FFileHelper::LoadFileToArray(Stored, *Path) && Stored.Num() == Bytes.Length()
			&& FMemory::Memcmp(Stored.GetData(), Bytes.Get(), Stored.Num()) == 0;
	}

	static bool WriteRecord(const FString& Path, const FString& Text)
	{
		auto& Files = IFileManager::Get();
		const FString Temp = Path + TEXT(".") + FGuid::NewGuid().ToString(EGuidFormats::Digits) + TEXT(".tmp");
		if (!Files.MakeDirectory(*FPaths::GetPath(Path), true)
			|| !FFileHelper::SaveStringToFile(Text, *Temp, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM,
				&Files, FILEWRITE_NoReplaceExisting) || !MatchesBytes(Temp, Text))
		{
			return false;
		}
		// IFileManager::Move(Replace=true) 先删旧文件。改用同目录 rename，失败保留旧记录。
		std::error_code Failure;
		std::filesystem::rename(Native(Temp), Native(Path), Failure);
		if (Failure)
		{
			if (MatchesBytes(Temp, Text)) Files.Delete(*Temp);
			return false;
		}
		return MatchesBytes(Path, Text);
	}

	static FString MakeRecord(const TSharedRef<FJsonObject>& Inputs, const TArray<FHotUpdateCookFile>& Files)
	{
		const auto Record = MakeShared<FJsonObject>();
		Record->SetNumberField(TEXT("schema"), 1);
		Record->SetStringField(TEXT("inputDigest"), Inputs->GetStringField(TEXT("fingerprint")));
		Record->SetObjectField(TEXT("inputs"), Inputs);
		TArray<TSharedPtr<FJsonValue>> Outputs;
		for (const auto& File : Files)
		{
			Outputs.Add(FileRecord(File.Key, File.Size, File.Hash, File.RelativePath, File.WriteTime));
		}
		Record->SetArrayField(TEXT("outputs"), MoveTemp(Outputs));
		Record->SetStringField(TEXT("recordDigest"), HashText(Json(Record)));
		return Json(Record);
	}

	// 旧记录只能为同一输入补充「此前确实生成过」的旁文件。按候选顺序重新构造整条记录并核对
	// 原始字节，禁止损坏记录、伪造项、重复键或缓存中的路径阻止重建或参与寻址。
	static bool KnownOutputs(const FString& Path, const FJsonObject& Stored, const TSharedRef<FJsonObject>& Inputs,
		const TArray<FHotUpdateCookFile>& Candidates, const TSet<FString>& Required, TSet<FString>& Known)
	{
		using namespace HotUpdateSnapshotJson;
		const FArray* Files = nullptr;
		if (!Stored.TryGetArrayField(TEXT("outputs"), Files) || Files->Num() > Candidates.Num()) return false;
		TArray<FHotUpdateCookFile> Prior;
		int32 Index = 0;
		for (const auto& Value : *Files)
		{
			const auto* Object = AsObject(Value);
			FString Key, Size, Time, Hash;
			if (!Object || !String(*Object, TEXT("key"), Key) || !String(*Object, TEXT("size"), Size)
				|| !String(*Object, TEXT("writeTime"), Time) || !String(*Object, TEXT("hash"), Hash)
				|| !IsDigest(Hash)) return false;
			while (Index < Candidates.Num() && Candidates[Index].Key != Key) ++Index;
			if (Index == Candidates.Num()) return false;
			auto& File = Prior.Add_GetRef(Candidates[Index++]);
			File.Hash = MoveTemp(Hash);
			File.Size = FCString::Atoi64(*Size);
			File.WriteTime = FCString::Atoi64(*Time);
			if (File.Size <= 0) return false;
			Known.Add(Key);
		}
		for (const auto& Key : Required) if (!Known.Contains(Key)) return false;
		return MatchesBytes(Path, MakeRecord(Inputs, Prior));
	}

	bool VerifyCache(const FString& Path, const TSharedRef<FJsonObject>& Inputs, bool bWrite,
		const TArray<FHotUpdateCookFile>& Candidates, const TSet<FString>& Required, FHotUpdateCookResult& Out)
	{
		const FString Expected = MakeRecord(Inputs, Out.Files);
		if (Expected.IsEmpty()) return Error(Out, TEXT("CookCacheWriteFailed"), TEXT("Cache"), TEXT("缓存序列化失败。"));

		// Skip 只比较按当前磁盘事实重建的完整记录（包括未知的新增旁文件），不是比较一份旧摘要。
		if (!bWrite && MatchesBytes(Path, Expected)) return true;
		TSharedPtr<FJsonObject> Stored;
		FString Previous;
		const FString Fingerprint = Inputs->GetStringField(TEXT("fingerprint"));
		const int64 Size = IFileManager::Get().FileSize(*Path);
		if (Size > 0 && Size <= 64 * 1024 * 1024 && HotUpdateSnapshotJson::Load(Path, Stored))
		{
			HotUpdateSnapshotJson::String(*Stored, TEXT("inputDigest"), Previous);
		}
		TSet<FString> Known;
		if (Previous == Fingerprint && KnownOutputs(Path, *Stored, Inputs, Candidates, Required, Known))
		{
			for (const auto& File : Out.Files) Known.Remove(File.Key);
			for (const auto& Key : Known)
			{
				Error(Out, TEXT("MissingCookOutput"), Key, TEXT("缺少此前已核实的 Cook 伴随文件。"));
			}
			if (!Known.IsEmpty()) return false;
		}
		if (!bWrite)
		{
			if (Previous.IsEmpty())
				return Error(Out, TEXT("CookCacheUnknown"), TEXT("Cache"), TEXT("无可验证的本机记录；旧 Cook 目录不能直接迁移到 Skip。"));
			if (Previous != Fingerprint)
				return Error(Out, TEXT("CookInputMismatch"), TEXT("Cache"), TEXT("平台、格式、引擎、配置或源及依赖发生变化。"));
			return Error(Out, TEXT("CookOutputMismatch"), TEXT("Cache"), TEXT("本机 Cook 文件、元数据或缓存记录已变化。"));
		}
		if (!WriteRecord(Path, Expected))
			return Error(Out, TEXT("CookCacheWriteFailed"), TEXT("Cache"), TEXT("本机 Cook 记录写入、替换或读回失败。"));
		return true;
	}
}

FString FHotUpdateCooker::GetCachePath(const FHotUpdateCookEnvironment& Env, const FHotUpdateCookRequest& Request)
{
	if (!HotUpdateCook::ValidEnvironment(Env)
		|| !HotUpdateCook::ValidTarget(Request.Platform, Request.TextureFormat, Request.Format)) return {};
	const FHotUpdateBuildPaths Paths(FPaths::GetPath(Env.ProjectFile) / TEXT("Saved"));
	return Paths.GetBuildRootDir() / TEXT("CookCache") / FHotUpdateBuildPaths::GetPlatformDirName(Request.Platform, Request.TextureFormat)
		/ (FString(HotUpdateCook::FormatName(Request.Format)) + TEXT(".json"));
}
