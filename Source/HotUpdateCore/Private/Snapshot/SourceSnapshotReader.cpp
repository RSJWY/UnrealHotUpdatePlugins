// Copyright czm. All Rights Reserved.

#include "Snapshot/SourceSnapshotReader.h"
#include "Assets/SourcePaths.h"
#include "Core/HotUpdateIntegrity.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Snapshot/SourceSnapshotJson.h"

namespace HotUpdateSnapshotJson
{
	using FResult = FHotUpdateSnapshotReadResult;
	using EMode = EHotUpdateBuildContainerMode;

	static FResult Failure(FName Code, const TCHAR* Message, const FString& Field = {})
	{
		// 不把路径、JSON 原文或尚未通过校验的部分记录带给调用方。
		FResult Result;
		Result.Diagnostics.Add({ Code, EHotUpdateDiagnosticSeverity::Error, TEXT("ReadSourceSnapshot"), Field,
			Message, TEXT("请核对基准版本、平台和原始文件清单。") });
		return Result;
	}

	static bool ReadPlatform(FResult& Result)
	{
		using EPlatform = EHotUpdateBuildPlatform;
		for (const auto Platform : { EPlatform::Windows, EPlatform::Android, EPlatform::IOS, EPlatform::Linux })
		{
			if (Result.Platform.Equals(FHotUpdateBuildPaths::GetPlatformDirName(Platform), ESearchCase::CaseSensitive))
			{
				Result.Snapshot.Platform = Platform;
				return true;
			}
		}
		return false;
	}

	static bool ReadVersion(const FJsonObject& Root, bool bBuild, FResult& Result, FHotUpdateVersionInfo& Info)
	{
		const bool bLegacy = !Root.HasField(TEXT("version")) && !bBuild;
		const TCHAR* Field = bLegacy ? TEXT("versionInfo") : TEXT("version");
		if (!Root.HasField(Field))
		{
			return !bBuild;
		}
		const FObject* Object = nullptr;
		if (!Root.TryGetObjectField(Field, Object) || !Object->IsValid())
		{
			return false;
		}
		const FJsonObject& Version = **Object;
		const TCHAR* VersionField = bLegacy ? TEXT("versionString") : TEXT("version");
		if (bBuild || Version.HasField(VersionField))
		{
			if (!String(Version, VersionField, Result.Snapshot.Version))
			{
				return false;
			}
			Info = FHotUpdateVersionInfo::FromString(Result.Snapshot.Version);
			if (!Info.bIsValid)
			{
				return false;
			}
		}
		if ((bBuild || Version.HasField(TEXT("platform")))
			&& (!String(Version, TEXT("platform"), Result.Platform) || !ReadPlatform(Result)))
		{
			return false;
		}
		Info.Platform = Result.Platform;
		if (Version.HasField(TEXT("timestamp")) && !Integer(Version, TEXT("timestamp"), Info.Timestamp))
		{
			return false;
		}
		if (Version.HasField(TEXT("assetFormat")))
		{
			if (!String(Version, TEXT("assetFormat"), Result.AssetFormat)
				|| (Result.AssetFormat != TEXT("pak") && Result.AssetFormat != TEXT("iostore")))
			{
				return false;
			}
			Result.Snapshot.AssetFormat = Result.AssetFormat == TEXT("pak") ? EMode::Pak : EMode::IoStore;
		}
		return true;
	}

	static bool Classify(FHotUpdateSourceEntry& Entry, bool bBuild)
	{
		FPaths::NormalizeFilename(Entry.Key);
		if (!IsPortablePath(Entry.Key))
		{
			return false;
		}
		// 与 SplitHashesByAssetType 一致；旧包头扩展名属于键的一部分，不能改成长包名。
		const FString Extension = FPaths::GetExtension(Entry.Key);
		if (!Extension.IsEmpty() && !FPackageName::IsPackageExtension(*Extension))
		{
			Entry.Kind = EHotUpdateSourceKind::UFS;
		}
		if (!Entry.Key.StartsWith(TEXT("/")))
		{
			return !bBuild; // 比较工具也能比较旧的相对键，但不能用它构建。
		}
		if (Entry.Kind == EHotUpdateSourceKind::UFS)
		{
			return Entry.Key.Find(TEXT("/"), ESearchCase::CaseSensitive, ESearchDir::FromStart, 1) != INDEX_NONE;
		}
		FString Name = Extension.IsEmpty() ? Entry.Key : Entry.Key.LeftChop(Extension.Len() + 1);
		return HotUpdateSnapshot::NormalizePackage(Name);
	}

	static bool ReadEntry(const FJsonObject& Object, bool bFiles, bool bBuild, FHotUpdateSourceEntry& Entry,
		FResult& Result, bool& bPatchSource)
	{
		if (!String(Object, bFiles ? TEXT("filePath") : TEXT("path"), Entry.Key) || !Classify(Entry, bBuild)
			|| !Integer(Object, bFiles ? TEXT("fileSize") : TEXT("size"), Entry.SourceBytes)
			|| !String(Object, bFiles ? TEXT("fileHash") : TEXT("hash"), Entry.SourceHash)
			|| Entry.SourceHash.TrimStartAndEnd().IsEmpty() || (bBuild && !IsDigest(Entry.SourceHash)))
		{
			return false;
		}
		if (Object.HasField(TEXT("chunkId")))
		{
			int32 ChunkId;
			if (!Integer(Object, TEXT("chunkId"), ChunkId, INDEX_NONE))
			{
				return false;
			}
			Result.LegacyChunkIds.Add(Entry.Key, ChunkId);
		}
		if (Object.HasField(TEXT("source")))
		{
			FString Source;
			if (!String(Object, TEXT("source"), Source) || (Source != TEXT("base") && Source != TEXT("patch")))
			{
				return false;
			}
			bPatchSource |= Source == TEXT("patch");
		}
		return true;
	}

	static bool ReadContainerFile(const FJsonObject& Object, const FString& Prefix, FHotUpdateFileInfo& File)
	{
		const FString Path = Prefix.IsEmpty() ? TEXT("path") : Prefix + TEXT("Path");
		const FString Size = Prefix.IsEmpty() ? TEXT("size") : Prefix + TEXT("Size");
		const FString Hash = Prefix.IsEmpty() ? TEXT("hash") : Prefix + TEXT("Hash");
		if ((Prefix == TEXT("utoc") || Prefix == TEXT("ucas"))
			&& !Object.HasField(Path) && !Object.HasField(Size) && !Object.HasField(Hash))
		{
			return true;
		}
		return String(Object, *Path, File.Path) && IsPortablePath(File.Path)
			&& HotUpdateIntegrity::IsSafeRelativePath(File.Path)
			&& (Prefix.IsEmpty() || FPaths::GetExtension(File.Path) == Prefix)
			&& Integer(Object, *Size, File.Size) && File.Size > 0
			&& String(Object, *Hash, File.Hash) && IsDigest(File.Hash);
	}

	static bool ReadContainer(const FJsonObject& Object, FHotUpdateContainerInfo& Container)
	{
		// Runtime 的 ParseManifestFromJson 有 HU_LOG / UObject 分支，也会将错误类型转换成合法值。
		// 这里严格填充 Runtime 的原结构，再调用其线程安全的公开完整性检查。
		FString Type;
		if (!String(Object, TEXT("containerName"), Container.ContainerName)
			|| !IsPortablePath(Container.ContainerName) || Container.ContainerName.Contains(TEXT("/"))
			|| !String(Object, TEXT("containerType"), Type)
			|| !String(Object, TEXT("originVersion"), Container.OriginVersion)
			|| !ReadContainerFile(Object, TEXT("pak"), Container.PakFile)
			|| !ReadContainerFile(Object, TEXT("utoc"), Container.UtocFile)
			|| !ReadContainerFile(Object, TEXT("ucas"), Container.UcasFile))
		{
			return false;
		}
		if (Type == TEXT("patch") || Type == TEXT("patch_pak"))
		{
			Container.ContainerType = EHotUpdateContainerType::Patch;
		}
		else if (Type != TEXT("base") && Type != TEXT("base_pak"))
		{
			return false;
		}
		if (Object.HasField(TEXT("additionalFiles")))
		{
			const FArray* Additional;
			if (!Object.TryGetArrayField(TEXT("additionalFiles"), Additional))
			{
				return false;
			}
			for (const auto& Value : *Additional)
			{
				const auto* File = AsObject(Value);
				if (!File || !ReadContainerFile(*File, {}, Container.AdditionalFiles.AddDefaulted_GetRef()))
				{
					return false;
				}
			}
		}
		return true;
	}

	static bool ReadHistory(const FJsonObject& Root, bool bBuild, bool bPatchSource,
		FHotUpdateManifest& Manifest, FResult& Result)
	{
		int32 Kind = 0;
		if ((Root.HasField(TEXT("packageKind")) && !Integer(Root, TEXT("packageKind"), Kind, 0, 1))
			|| (Root.HasField(TEXT("baseVersion")) && (!String(Root, TEXT("baseVersion"), Result.BaseVersion)
				|| !FHotUpdateVersionInfo::FromString(Result.BaseVersion).bIsValid)))
		{
			return false;
		}
		const bool bPatch = Kind == static_cast<int32>(EHotUpdatePackageKind::Patch);
		Manifest.PackageKind = bPatch ? EHotUpdatePackageKind::Patch : EHotUpdatePackageKind::Base;
		const FArray* Containers = nullptr;
		if (Root.HasField(TEXT("containers")) && !Root.TryGetArrayField(TEXT("containers"), Containers))
		{
			return false;
		}
		if (!Containers || !Manifest.VersionInfo.bIsValid || Result.Platform.IsEmpty())
		{
			if (bBuild)
			{
				return false;
			}
			Result.Diagnostics.Add({ TEXT("CompareOnly"), EHotUpdateDiagnosticSeverity::Info, TEXT("ReadSourceSnapshot"),
				{}, TEXT("旧清单缺少完整版本、平台或容器信息，仅可比较源记录。"), {} });
			return true;
		}

		const FString& Version = Result.Snapshot.Version;
		if (!bPatch)
		{
			// 最小首包也有 patch 容器和 source=patch。不能单凭它们判为补丁；
			// 反过来，有历史来源、差异摘要或异版首包关联时不得把缺少 kind 的补丁猜成首包。
			if ((!Result.BaseVersion.IsEmpty() && Result.BaseVersion != Version) || Root.HasField(TEXT("diffSummary"))
				|| (bPatchSource && Containers->IsEmpty())
				|| (!Root.HasField(TEXT("packageKind")) && Result.BaseVersion.IsEmpty() && !Containers->IsEmpty()))
			{
				return false;
			}
			Result.BaseVersion = Version;
		}
		Manifest.BaseVersion = Result.BaseVersion;
		FHotUpdateVersionInfo Base = FHotUpdateVersionInfo::FromString(Result.BaseVersion);
		Base.Platform = Result.Platform;
		if (bPatch && (!Base.bIsValid || !(Manifest.VersionInfo > Base) || Containers->IsEmpty()))
		{
			return false;
		}
		bool bHasCurrentPatch = false;
		for (const auto& Value : *Containers)
		{
			const auto* Object = AsObject(Value);
			auto& Container = Manifest.Containers.AddDefaulted_GetRef();
			if (!Object || !ReadContainer(*Object, Container) || (!bPatch && Container.OriginVersion != Version)
				|| (Result.Snapshot.AssetFormat == EMode::Pak && !Container.UtocFile.Path.IsEmpty()))
			{
				return false;
			}
			const FHotUpdateVersionInfo Origin = FHotUpdateVersionInfo::FromString(Container.OriginVersion);
			if (!Origin.bIsValid || Origin < Base || Origin > Manifest.VersionInfo)
			{
				return false;
			}
			bHasCurrentPatch |= Container.ContainerType == EHotUpdateContainerType::Patch && Container.OriginVersion == Version;
		}
		FString Error;
		// 这里只验证基线结构；没有客户端的首包身份，不声称已验证最小包覆盖或实物。
		return (!bPatch || bHasCurrentPatch) && HotUpdateIntegrity::ValidateManifest(Manifest, Base, {}, false, Error);
	}
}

FHotUpdateSnapshotReadResult FHotUpdateSourceSnapshotReader::Read(const FString& FileManifestPath,
	const FHotUpdateSnapshotReadOptions& Options)
{
	using namespace HotUpdateSnapshotJson;
	if (Options.Mode != EHotUpdateSnapshotReadMode::Compare && Options.Mode != EHotUpdateSnapshotReadMode::Build)
	{
		return Failure(TEXT("InvalidReadMode"), TEXT("未知的文件清单读取模式。"));
	}
	FResult Result;
	FObject Root;
	if (!Load(FileManifestPath, Root, &Result.FileManifestHash))
	{
		return Failure(TEXT("InvalidManifest"), TEXT("无法读取文件清单、JSON 无效或含重复字段。"));
	}
	const bool bBuild = Options.Mode == EHotUpdateSnapshotReadMode::Build;
	auto Manifest = MakeShared<FHotUpdateManifest>();
	if (!ReadVersion(*Root, bBuild, Result, Manifest->VersionInfo))
	{
		return Failure(TEXT("InvalidIdentity"), TEXT("基准清单版本、平台或资产格式无效。"), TEXT("version"));
	}
	auto& Snapshot = Result.Snapshot;
	if (!Options.ExpectedVersion.IsEmpty() && Options.ExpectedVersion != Snapshot.Version)
	{
		return Failure(TEXT("VersionMismatch"), TEXT("清单与指定的直接基准版本不符。"), TEXT("version.version"));
	}
	if (!Options.ExpectedPlatform.IsEmpty() && !Options.ExpectedPlatform.Equals(Result.Platform, ESearchCase::CaseSensitive))
	{
		return Failure(TEXT("PlatformMismatch"), TEXT("清单与指定的平台不符。"), TEXT("version.platform"));
	}

	// files 存在时为权威集合，损坏时绝不改读 assets。
	const bool bFiles = Root->HasField(TEXT("files"));
	const TCHAR* Field = bFiles ? TEXT("files") : TEXT("assets");
	const FArray* Entries;
	if (!Root->TryGetArrayField(Field, Entries) || (bBuild && Entries->IsEmpty()))
	{
		return Failure(TEXT("MissingSources"), TEXT("清单缺少可用的源记录数组。"), Field);
	}
	TSet<FString> Keys;
	bool bPatchSource = false;
	bool bHasPackage = false;
	int64 Total = 0;
	Snapshot.Entries.Reserve(Entries->Num());
	for (int32 Index = 0; Index < Entries->Num(); ++Index)
	{
		const auto* Object = AsObject((*Entries)[Index]);
		auto& Entry = Snapshot.Entries.AddDefaulted_GetRef();
		if (!Object || !ReadEntry(*Object, bFiles, bBuild, Entry, Result, bPatchSource)
			|| Entry.SourceBytes > MAX_int64 - Total)
		{
			return Failure(TEXT("InvalidSource"), TEXT("源键、大小、哈希或归属字段无效。"),
				FString::Printf(TEXT("%s[%d]"), Field, Index));
		}
		// 仅用包名检查唯一性：旧清单可保留包头后缀，但不能同时出现同一包的两种写法。
		FString Identity = Entry.Kind == EHotUpdateSourceKind::Package
			? FPaths::GetBaseFilename(Entry.Key, false) : Entry.Key;
		bool bDuplicate = false;
		Keys.Add(MoveTemp(Identity), &bDuplicate);
		if (bDuplicate)
		{
			return Failure(TEXT("KeyConflict"), TEXT("源记录键重复、包名别名或大小写冲突。"), Entry.Key);
		}
		Total += Entry.SourceBytes;
		bHasPackage |= Entry.Kind == EHotUpdateSourceKind::Package;
	}
	if (!ReadHistory(*Root, bBuild, bPatchSource, *Manifest, Result))
	{
		return Failure(TEXT("InvalidHistory"), TEXT("原始首包关联或容器记录缺失、冲突或无效。"));
	}
	if (!Manifest->BaseVersion.IsEmpty())
	{
		Result.Manifest = Manifest;
	}
	Snapshot.Entries.Sort([](const auto& A, const auto& B) { return A.Key.Compare(B.Key, ESearchCase::CaseSensitive) < 0; });
	Snapshot.Status = bHasPackage ? EHotUpdateInputStatus::Ready
		: Entries->IsEmpty() ? EHotUpdateInputStatus::Empty : EHotUpdateInputStatus::UFSOnly;
	Result.bSuccess = true;
	if (Options.bReadExtension)
	{
		ReadExtension(FileManifestPath, Result);
	}
	return Result;
}
