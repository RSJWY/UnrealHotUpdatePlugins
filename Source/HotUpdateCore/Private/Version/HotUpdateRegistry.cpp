// Copyright czm. All Rights Reserved.

#include "Version/HotUpdateRegistry.h"

#include "Containers/StringConv.h"
#include "Core/HotUpdateTypes.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformMutex.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/SecureHash.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "Snapshot/SourceSnapshotJson.h"
#include <filesystem>

#if PLATFORM_WINDOWS
#include "Windows/WindowsHWrapper.h"
#endif

bool FHotUpdateRegistrySnapshot::Contains(const FString& Version, EHotUpdateBuildPlatform Platform) const
{
	const auto Key = FHotUpdateVersionInfo::FromString(Version);
	return Key.bIsValid && Records.ContainsByPredicate([&](const auto& Item)
	{
		return Item.Platform == Platform && FHotUpdateVersionInfo::FromString(Item.VersionString) == Key;
	});
}

namespace HotUpdateRegistry
{
	using namespace HotUpdateSnapshotJson;
	using FRecord = FHotUpdateRegistryRecord;
	using FSnapshot = FHotUpdateRegistrySnapshot;
	using FCandidate = FHotUpdateRegistryCandidate;
	using FDiagnostics = TArray<FHotUpdateDiagnostic>;
	using EPlatform = EHotUpdateBuildPlatform;
	using EKind = EHotUpdateBuildKind;
	namespace fs = std::filesystem;

	static constexpr const TCHAR* Filename = TEXT("VersionRegistry.json");
	static constexpr int64 MaxBytes = 64 * 1024 * 1024;

	static bool Fail(FDiagnostics& Diagnostics, FName Code, const FString& Key, const TCHAR* Message)
	{
		Diagnostics.Add({ Code, EHotUpdateDiagnosticSeverity::Error, TEXT("VersionRegistry"), Key, Message,
			Code == TEXT("TargetExists") ? TEXT("请改用新版本，或通过版本管理检查依赖后清理。")
				: TEXT("请核对原表、目录权限和未完成的提交记录；不要直接覆盖已有版本。") });
		return false;
	}

	static fs::path Native(const FString& Path)
	{
#if PLATFORM_WINDOWS
		return fs::path(*Path);
#else
		return fs::path(TCHAR_TO_UTF8(*Path));
#endif
	}

	static bool PlainOrAbsent(const FString& Path, fs::file_type Type, bool& bAbsent)
	{
		std::error_code Error;
		const auto Status = fs::symlink_status(Native(Path), Error);
		bAbsent = Status.type() == fs::file_type::not_found;
		if (bAbsent) return true;
		if (Error || Status.type() != Type) return false;
#if PLATFORM_WINDOWS
		const auto Attributes = ::GetFileAttributesW(*Path);
		if (Attributes == INVALID_FILE_ATTRIBUTES || (Attributes & FILE_ATTRIBUTE_REPARSE_POINT)) return false;
#endif
		return true;
	}

	static FString Digest(const TArray<uint8>& Bytes)
	{
		return FSHA1::HashBuffer(Bytes.GetData(), Bytes.Num()).ToString().ToLower();
	}

	static bool Decode(const TArray<uint8>& Bytes, FObject& Root)
	{
		if (Bytes.IsEmpty() || Bytes.Num() > MaxBytes) return false;
		FString Text;
		FFileHelper::BufferToString(Text, Bytes.GetData(), Bytes.Num());
		return Parse(Text, Root) && Root->HasTypedField<EJson::Array>(TEXT("versions"));
	}

	// 历史表可能只有身份和基线字段；存在的属性必须有正确类型。无效平台不能静默变成 Windows。
	static bool DecodeRows(const TArray<uint8>& Bytes, TArray<FRecord>& Records)
	{
		FObject Root;
		if (!Decode(Bytes, Root)) return false;
		TMap<EPlatform, TSet<FHotUpdateVersionInfo>> Seen;
		for (const auto& Value : Root->GetArrayField(TEXT("versions")))
		{
			const auto* Row = AsObject(Value);
			int32 Platform, Kind;
			FRecord Record;
			FString Date;
			if (!Row || !String(*Row, TEXT("versionString"), Record.VersionString)
				|| !Integer(*Row, TEXT("packageKind"), Kind, 0, 1)
				|| !Integer(*Row, TEXT("platform"), Platform, 0, static_cast<int32>(EPlatform::Linux))
				|| !String(*Row, TEXT("baseVersion"), Record.BaseVersion)
				|| (Row->HasField(TEXT("fileManifestPath")) && !String(*Row, TEXT("fileManifestPath"), Record.FileManifestPath))
				|| (Row->HasField(TEXT("utocPath")) && !String(*Row, TEXT("utocPath"), Record.UtocPath))
				|| (Row->HasField(TEXT("assetCount")) && !Integer(*Row, TEXT("assetCount"), Record.AssetCount))
				|| (Row->HasField(TEXT("packageSize")) && !Integer(*Row, TEXT("packageSize"), Record.PackageSize))
				|| (Row->HasField(TEXT("createdTime")) && (!String(*Row, TEXT("createdTime"), Date)
					|| !FDateTime::ParseIso8601(*Date, Record.CreatedTime))))
			{
				return false;
			}
			Record.Kind = Kind == 0 ? EKind::Base : EKind::Patch;
			Record.Platform = static_cast<EPlatform>(Platform);
			const auto Version = FHotUpdateVersionInfo::FromString(Record.VersionString);
			auto& OnPlatform = Seen.FindOrAdd(Record.Platform);
			if (!Version.bIsValid || OnPlatform.Contains(Version)) return false;
			OnPlatform.Add(Version);
			Records.Add(MoveTemp(Record));
		}
		return true;
	}

	bool Read(const FHotUpdateBuildPaths& Paths, FSnapshot& Out, FDiagnostics& Diagnostics)
	{
		FSnapshot State;
		bool bAbsent;
		const FString Build = FPaths::ConvertRelativePathToFull(Paths.GetBuildRootDir());
		if (!PlainOrAbsent(FPaths::GetPath(Build), fs::file_type::directory, bAbsent))
			return Fail(Diagnostics, TEXT("RegistryReadFailed"), Filename, TEXT("Saved 目录不可访问或被重定向。"));
		int32 Index = 0;
		for (const auto& Root : { Paths.GetBuildRootDir(), Paths.GetVersionsRootDir(), Paths.GetLegacyVersionRootDir() })
		{
			++Index;
			const FString Directory = FPaths::ConvertRelativePathToFull(Root);
			const FString Path = Directory / Filename;
			if (!PlainOrAbsent(Directory, fs::file_type::directory, bAbsent)
				|| !PlainOrAbsent(Path, fs::file_type::regular, bAbsent))
				return Fail(Diagnostics, TEXT("RegistryReadFailed"), Path, TEXT("注册表路径不可用或被重定向。"));
			if (bAbsent) continue;
			const int64 Size = IFileManager::Get().FileSize(*Path);
			if (Size <= 0 || Size > MaxBytes || !FFileHelper::LoadFileToArray(State.OriginalBytes, *Path, FILEREAD_Silent)
				|| State.OriginalBytes.Num() != Size)
				return Fail(Diagnostics, TEXT("RegistryReadFailed"), Path, TEXT("无法完整读取注册表。"));
			if (!DecodeRows(State.OriginalBytes, State.Records))
				return Fail(Diagnostics, TEXT("InvalidRegistry"), Path, TEXT("注册表字段无效或同一平台存在重复版本。"));
			State.Digest = Digest(State.OriginalBytes);
			if (Index != 1)
			{
				State.Digest = FString::Printf(TEXT("legacy%d:%s"), Index, *State.Digest);
				State.bNeedsMigration = true;
			}
			for (auto& Record : State.Records)
			{
				for (FString* Field : { &Record.FileManifestPath, &Record.UtocPath })
				{
					const FString Moved = Paths.RemapLegacyBuildPath(*Field);
					if (Moved != *Field && FPaths::FileExists(Moved))
					{
						*Field = Moved;
						State.bNeedsMigration = true;
					}
				}
			}
			break;
		}
		if (State.Digest.IsEmpty()) State.Digest = TEXT("absent");
		Out = MoveTemp(State);
		return true;
	}

	static TSharedRef<FJsonValue> Encode(const FRecord& Record)
	{
		const auto Row = MakeShared<FJsonObject>();
		Row->SetStringField(TEXT("versionString"), Record.VersionString);
		Row->SetNumberField(TEXT("packageKind"), Record.Kind == EKind::Base ? 0 : 1);
		Row->SetStringField(TEXT("baseVersion"), Record.BaseVersion);
		Row->SetNumberField(TEXT("platform"), static_cast<int32>(Record.Platform));
		Row->SetStringField(TEXT("createdTime"), Record.CreatedTime.ToIso8601());
		Row->SetStringField(TEXT("fileManifestPath"), Record.FileManifestPath);
		Row->SetStringField(TEXT("utocPath"), Record.UtocPath);
		Row->SetNumberField(TEXT("assetCount"), Record.AssetCount);
		Row->SetNumberField(TEXT("packageSize"), Record.PackageSize);
		return MakeShared<FJsonValueObject>(Row);
	}

	static bool MakeCandidate(const FSnapshot& Original, const FRecord* Add, const TArray<FString>& Remove,
		EPlatform Platform, FCandidate& Out, FDiagnostics& Diagnostics)
	{
		FObject Root = MakeShared<FJsonObject>();
		FArray Rows;
		if (!Original.OriginalBytes.IsEmpty())
		{
			if (!Decode(Original.OriginalBytes, Root))
				return Fail(Diagnostics, TEXT("InvalidRegistry"), Filename, TEXT("原注册表快照不可用。"));
			Rows = Root->GetArrayField(TEXT("versions"));
		}
		if (Original.Digest.IsEmpty() || Rows.Num() != Original.Records.Num())
			return Fail(Diagnostics, TEXT("InvalidRegistry"), Filename, TEXT("未取得有效的注册表快照。"));
		bool bRemoved = false;
		for (int32 I = Rows.Num() - 1; I >= 0; --I)
		{
			const auto& Record = Original.Records[I];
			if (Record.Platform == Platform && Remove.Contains(Record.VersionString))
			{
				Rows.RemoveAt(I);
				bRemoved = true;
			}
			else if (Original.bNeedsMigration)
			{
				// 保留旧记录及未知扩展字段，只修正存在新实物的路径。
				auto Row = Rows[I]->AsObject();
				if (!Record.FileManifestPath.IsEmpty()) Row->SetStringField(TEXT("fileManifestPath"), Record.FileManifestPath);
				if (!Record.UtocPath.IsEmpty()) Row->SetStringField(TEXT("utocPath"), Record.UtocPath);
			}
		}
		if (!Add && (Remove.IsEmpty() ? !Original.bNeedsMigration : !bRemoved)) return false;
		if (Add) Rows.Add(Encode(*Add));
		Root->SetArrayField(TEXT("versions"), MoveTemp(Rows));
		FString Text;
		if (!FJsonSerializer::Serialize(Root.ToSharedRef(), TJsonWriterFactory<>::Create(&Text)))
			return Fail(Diagnostics, TEXT("RegistryWriteFailed"), Filename, TEXT("无法序列化候选注册表。"));
		const FTCHARToUTF8 Utf8(*Text);
		FCandidate Candidate;
		Candidate.Bytes.Append(reinterpret_cast<const uint8*>(Utf8.Get()), Utf8.Length());
		TArray<FRecord> Parsed;
		if (!DecodeRows(Candidate.Bytes, Parsed))
			return Fail(Diagnostics, TEXT("InvalidRegistry"), Filename, TEXT("候选注册表读回失败。"));
		Candidate.BasedOn = Original.Digest;
		Candidate.Digest = Digest(Candidate.Bytes);
		Out = MoveTemp(Candidate);
		return true;
	}

	bool Prepare(const FSnapshot& Original, const FRecord& Record, FCandidate& Out, FDiagnostics& Diagnostics)
	{
		const auto Version = FHotUpdateVersionInfo::FromString(Record.VersionString);
		const auto Parent = FHotUpdateVersionInfo::FromString(Record.BaseVersion);
		if (!Version.bIsValid || Record.Platform < EPlatform::Windows || Record.Platform > EPlatform::Linux
			|| Record.FileManifestPath.IsEmpty() || Record.AssetCount < 0 || Record.PackageSize < 0
			|| Record.PackageSize > 9007199254740991LL
			|| (Record.Kind == EKind::Base ? !Record.BaseVersion.IsEmpty()
				: Record.Kind != EKind::Patch || !Parent.bIsValid || !(Version > Parent)))
			return Fail(Diagnostics, TEXT("InvalidRegistryRecord"), Record.VersionString, TEXT("版本、直接基准、平台或清单路径无效。"));
		if (Original.Contains(Record.VersionString, Record.Platform))
			return Fail(Diagnostics, TEXT("TargetExists"), Record.VersionString, TEXT("该版本和平台已有注册记录。"));
		return MakeCandidate(Original, &Record, {}, Record.Platform, Out, Diagnostics);
	}

	bool PrepareMaintenance(const FSnapshot& Original, const TArray<FString>& RemoveVersions, EPlatform Platform,
		FCandidate& Out, FDiagnostics& Diagnostics)
	{
		return MakeCandidate(Original, nullptr, RemoveVersions, Platform, Out, Diagnostics);
	}

	bool Replace(const FHotUpdateBuildPaths& Paths, const FSnapshot& Original, const FCandidate& Candidate,
		FSnapshot& ReadBack, FDiagnostics& Diagnostics)
	{
		const FString Directory = FPaths::ConvertRelativePathToFull(Paths.GetBuildRootDir());
		const FString Target = Directory / Filename;
		TArray<FRecord> Checked;
		if (Candidate.BasedOn != Original.Digest || !DecodeRows(Candidate.Bytes, Checked) || Digest(Candidate.Bytes) != Candidate.Digest)
			return Fail(Diagnostics, TEXT("InvalidRegistry"), Target, TEXT("候选注册表与预检快照不匹配。"));

		// 04 写锁覆盖完整构建。还需串行化旧管理页等只执行一次读改写的调用，避免并发丢行。
		const FTCHARToUTF8 Key(*Target.ToLower());
		const UE::FPlatformSystemWideMutex Lock(TEXT("HotUpdateRegistry_") + FSHA1::HashBuffer(Key.Get(), Key.Length()).ToString());
		if (!Lock.IsValid())
			return Fail(Diagnostics, TEXT("RegistryBusy"), Target, TEXT("另一任务正在写入注册表。"));

		FSnapshot Current;
		const auto Unchanged = [&]
		{
			if (!Read(Paths, Current, Diagnostics)) return false;
			return Current.Digest == Original.Digest
				|| Fail(Diagnostics, TEXT("RegistryChanged"), Target, TEXT("注册表已由其他进程修改，停止覆盖。"));
		};
		if (!Unchanged()) return false;
		auto& Files = IFileManager::Get();
		const FString Temp = Target + TEXT(".") + FGuid::NewGuid().ToString(EGuidFormats::Digits) + TEXT(".tmp");
		if (!Files.MakeDirectory(*Directory, true)
			|| !FFileHelper::SaveArrayToFile(Candidate.Bytes, *Temp, &Files, FILEWRITE_NoReplaceExisting))
			return Fail(Diagnostics, TEXT("RegistryWriteFailed"), Target, TEXT("无法在注册表目录独占写入临时文件。"));
		const auto Verify = [&]
		{
			bool bAbsent;
			TArray<uint8> Bytes;
			return PlainOrAbsent(Temp, fs::file_type::regular, bAbsent) && !bAbsent
				&& FFileHelper::LoadFileToArray(Bytes, *Temp, FILEREAD_Silent) && Bytes == Candidate.Bytes;
		};
		if (!Verify()) return Fail(Diagnostics, TEXT("RegistryReadBackFailed"), Temp, TEXT("临时注册表读回不一致，保留现场。"));
		if (!Unchanged())
		{
			if (Verify()) Files.Delete(*Temp);
			return false;
		}
		// IFileManager::Move(Replace=true) 会先删除已有文件。不允许出现「旧表已删，新表未写」的窗口。
		const bool bHadTarget = IsDigest(Original.Digest);
#if PLATFORM_WINDOWS
		const bool bReplaced = ::MoveFileExW(*Temp, *Target, MOVEFILE_WRITE_THROUGH | (bHadTarget ? MOVEFILE_REPLACE_EXISTING : 0)) != 0;
#else
		std::error_code Error;
		if (bHadTarget) fs::rename(Native(Temp), Native(Target), Error);
		else fs::create_hard_link(Native(Temp), Native(Target), Error);
		const bool bReplaced = !Error;
		if (bReplaced && !bHadTarget) Files.Delete(*Temp);
#endif
		if (!bReplaced)
		{
			if (Verify()) Files.Delete(*Temp);
			return Fail(Diagnostics, TEXT("RegistryReplaceFailed"), Target, TEXT("注册表替换失败，请核对原表和目录权限。"));
		}
		if (!Read(Paths, Current, Diagnostics) || Current.Digest != Candidate.Digest || Current.OriginalBytes != Candidate.Bytes)
			return Fail(Diagnostics, TEXT("RegistryReadBackFailed"), Target, TEXT("替换后的注册表无法确认，停止本轮写入。"));
		ReadBack = MoveTemp(Current);
		return true;
	}
}
