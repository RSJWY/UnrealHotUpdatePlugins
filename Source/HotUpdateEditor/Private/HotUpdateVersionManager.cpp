// Copyright czm. All Rights Reserved.

#include "HotUpdateVersionManager.h"
#include "HotUpdateEditor.h"
#include "HotUpdateUtils.h"
#include "Misc/Paths.h"
#include "Version/HotUpdateRegistry.h"

bool FHotUpdateVersionManager::CheckNewTarget(const FString& Version, EHotUpdatePlatform Platform,
	const TArray<FString>& Directories, FString& OutError)
{
	FHotUpdateRegistrySnapshot Table;
	TArray<FHotUpdateDiagnostic> Diagnostics;
	if (!HotUpdateRegistry::Read(FHotUpdateBuildPaths(), Table, Diagnostics))
	{
		OutError = TEXT("无法核实版本注册表，未写入目标目录。");
		return false;
	}
	if (Table.Contains(Version, static_cast<EHotUpdateBuildPlatform>(Platform))
		|| Directories.ContainsByPredicate([](const FString& Dir)
		{
			return FPaths::DirectoryExists(Dir) || FPaths::FileExists(Dir);
		}))
	{
		OutError = FString::Printf(TEXT("[TargetExists] %s 在该平台已有目录或注册记录，请改用新版本或先通过版本管理清理。"), *Version);
		return false;
	}
	return true;
}

bool FHotUpdateVersionManager::RegisterVersion(const FHotUpdateEditorVersionInfo& VersionInfo)
{
	if (VersionInfo.VersionString.IsEmpty())
	{
		return false;
	}

	FScopeLock Lock(&RegistryLock);

	return UpdateRegistry(&VersionInfo, {}, VersionInfo.Platform);
}

bool FHotUpdateVersionManager::UnregisterVersion(const FString& VersionString, EHotUpdatePlatform Platform)
{
	return UnregisterVersions({ VersionString }, Platform);
}

bool FHotUpdateVersionManager::UnregisterVersions(const TArray<FString>& VersionStrings, EHotUpdatePlatform Platform)
{
	if (VersionStrings.IsEmpty())
	{
		return false;
	}

	FScopeLock Lock(&RegistryLock);

	return UpdateRegistry(nullptr, VersionStrings, Platform);
}

TArray<FHotUpdateEditorVersionInfo> FHotUpdateVersionManager::GetVersionHistory(const EHotUpdatePlatform Platform)
{
	FScopeLock Lock(&RegistryLock);

	if (!bRegistryLoaded)
	{
		LoadVersionRegistry();
	}

	TArray<FHotUpdateEditorVersionInfo> Result;

	for (const auto& Pair : VersionRegistry)
	{
		if (const FHotUpdateEditorVersionInfo* Info = Pair.Value.Find(Platform))
		{
			Result.Add(*Info);
		}
	}

	// 按创建时间降序排序
	Result.Sort([](const FHotUpdateEditorVersionInfo& A, const FHotUpdateEditorVersionInfo& B)
	{
		return A.CreatedTime > B.CreatedTime;
	});

	return Result;
}

FHotUpdateEditorVersionInfo FHotUpdateVersionManager::GetVersionInfo(const FString& VersionString, EHotUpdatePlatform Platform)
{
	FScopeLock Lock(&RegistryLock);

	if (!bRegistryLoaded)
	{
		LoadVersionRegistry();
	}

	if (const TMap<EHotUpdatePlatform, FHotUpdateEditorVersionInfo>* PlatformMap = VersionRegistry.Find(VersionString))
	{
		if (const FHotUpdateEditorVersionInfo* Info = PlatformMap->Find(Platform))
		{
			return *Info;
		}
	}

	return FHotUpdateEditorVersionInfo();
}

TArray<FString> FHotUpdateVersionManager::GetBaseVersions(EHotUpdatePlatform Platform)
{
	FScopeLock Lock(&RegistryLock);

	if (!bRegistryLoaded)
	{
		LoadVersionRegistry();
	}

	TArray<FString> Result;

	for (const auto& Pair : VersionRegistry)
	{
		const FHotUpdateEditorVersionInfo* Info = Pair.Value.Find(Platform);
		if (Info && Info->PackageKind == EHotUpdatePackageKind::Base)
		{
			Result.Add(Info->VersionString);
		}
	}

	// 排序
	Result.Sort([this](const FString& A, const FString& B)
	{
		return CompareVersions(A, B) > 0;
	});

	return Result;
}

TArray<FHotUpdateVersionSelectItem> FHotUpdateVersionManager::GetSelectableVersions(EHotUpdatePlatform Platform)
{
	FScopeLock Lock(&RegistryLock);

	if (!bRegistryLoaded)
	{
		LoadVersionRegistry();
	}

	TArray<FHotUpdateVersionSelectItem> Result;

	for (const auto& Pair : VersionRegistry)
	{
		if (const FHotUpdateEditorVersionInfo* Info = Pair.Value.Find(Platform))
		{
			FHotUpdateVersionSelectItem Item;
			Item.VersionString = Info->VersionString;
			Item.PackageKind = Info->PackageKind;
			Item.Platform = Info->Platform;
			Item.BaseVersion = Info->BaseVersion;
			Item.FileManifestPath = Info->FileManifestPath;
			Item.CreatedTime = Info->CreatedTime;

			// 生成显示名称
			if (Info->PackageKind == EHotUpdatePackageKind::Base)
			{
				Item.DisplayName = FString::Printf(TEXT("%s (基础包)"), *Info->VersionString);
			}
			else
			{
				Item.DisplayName = FString::Printf(TEXT("%s (热更包，基于 %s)"),
					*Info->VersionString, *Info->BaseVersion);
			}

			Result.Add(Item);
		}
	}

	// 按创建时间降序排序
	Result.Sort([](const FHotUpdateVersionSelectItem& A, const FHotUpdateVersionSelectItem& B)
	{
		return A.CreatedTime > B.CreatedTime;
	});

	return Result;
}

FString FHotUpdateVersionManager::GetVersionRootDir()
{
	return HotUpdateUtils::GetVersionsRootDir();
}

FString FHotUpdateVersionManager::GetVersionDir(const FString& VersionString, EHotUpdatePlatform Platform)
{
	return FPaths::Combine(GetVersionRootDir(), VersionString, HotUpdateUtils::GetPlatformString(Platform));
}

FString FHotUpdateVersionManager::GetVersionDir(const FString& VersionString, EHotUpdatePlatform Platform, EHotUpdateAndroidTextureFormat AndroidTextureFormat)
{
	return FPaths::Combine(GetVersionRootDir(), VersionString, HotUpdateUtils::GetPlatformDirName(Platform, AndroidTextureFormat));
}

bool FHotUpdateVersionManager::VersionExists(const FString& VersionString, EHotUpdatePlatform Platform)
{
	FScopeLock Lock(&RegistryLock);

	if (!bRegistryLoaded)
	{
		LoadVersionRegistry();
	}

	const TMap<EHotUpdatePlatform, FHotUpdateEditorVersionInfo>* PlatformMap = VersionRegistry.Find(VersionString);
	return PlatformMap && PlatformMap->Contains(Platform);
}

void FHotUpdateVersionManager::ReloadRegistry()
{
	FScopeLock Lock(&RegistryLock);
	bRegistryLoaded = false;
	VersionRegistry.Empty();
}

bool FHotUpdateVersionManager::LoadVersionRegistry()
{
	return UpdateRegistry(nullptr, {}, EHotUpdatePlatform::Windows);
}

bool FHotUpdateVersionManager::UpdateRegistry(const FHotUpdateEditorVersionInfo* Add,
	const TArray<FString>& RemoveVersions, EHotUpdatePlatform Platform)
{
	const FHotUpdateBuildPaths Paths(RegistrySavedDir.IsEmpty() ? FPaths::ProjectSavedDir() : RegistrySavedDir);
	TArray<FHotUpdateDiagnostic> Diagnostics;
	const auto Report = [&]
	{
		for (const auto& Diagnostic : Diagnostics)
		{
			UE_LOG(LogHotUpdateEditor, Warning, TEXT("[%s] %s: %s %s"), *Diagnostic.Code.ToString(),
				*Diagnostic.ResourceKey, *Diagnostic.Message, *Diagnostic.Remedy);
		}
	};
	const auto Publish = [this](const FHotUpdateRegistrySnapshot& Table)
	{
		decltype(VersionRegistry) Next;
		for (const auto& Row : Table.Records)
		{
			FHotUpdateEditorVersionInfo Info;
			Info.VersionString = Row.VersionString;
			Info.PackageKind = Row.Kind == EHotUpdateBuildKind::Base ? EHotUpdatePackageKind::Base : EHotUpdatePackageKind::Patch;
			Info.BaseVersion = Row.BaseVersion;
			Info.Platform = static_cast<EHotUpdatePlatform>(Row.Platform);
			Info.CreatedTime = Row.CreatedTime;
			Info.FileManifestPath = Row.FileManifestPath;
			Info.UtocPath = Row.UtocPath;
			Info.AssetCount = Row.AssetCount;
			Info.PackageSize = Row.PackageSize;
			Next.FindOrAdd(Row.VersionString).Add(Info.Platform, Info);
		}
		VersionRegistry = MoveTemp(Next);
		bRegistryLoaded = true;
	};

	// 不能在另一个管理器保存后，拿本实例上次读到的旧表覆盖它。
	FHotUpdateRegistrySnapshot Original;
	if (!HotUpdateRegistry::Read(Paths, Original, Diagnostics))
	{
		bRegistryLoaded = false;
		Report();
		return false;
	}
	const bool bLoad = !Add && RemoveVersions.IsEmpty();
	if (bLoad && !Original.bNeedsMigration)
	{
		Publish(Original);
		return true;
	}

	FHotUpdateRegistryCandidate Candidate;
	bool bPrepared;
	if (Add)
	{
		FHotUpdateRegistryRecord Record;
		Record.VersionString = Add->VersionString;
		Record.Kind = static_cast<EHotUpdateBuildKind>(Add->PackageKind);
		Record.BaseVersion = Add->BaseVersion;
		Record.Platform = static_cast<EHotUpdateBuildPlatform>(Add->Platform);
		Record.CreatedTime = Add->CreatedTime;
		Record.FileManifestPath = Add->FileManifestPath;
		Record.UtocPath = Add->UtocPath;
		Record.AssetCount = Add->AssetCount;
		Record.PackageSize = Add->PackageSize;
		bPrepared = HotUpdateRegistry::Prepare(Original, Record, Candidate, Diagnostics);
	}
	else
	{
		bPrepared = HotUpdateRegistry::PrepareMaintenance(Original, RemoveVersions,
			static_cast<EHotUpdateBuildPlatform>(Platform), Candidate, Diagnostics);
	}

	FHotUpdateRegistrySnapshot ReadBack;
	if (bPrepared && HotUpdateRegistry::Replace(Paths, Original, Candidate, ReadBack, Diagnostics))
	{
		Publish(ReadBack);
		return true;
	}
	// 替换失败不代表磁盘一定没变。旧位置保留为恢复资料，绝不删除未知归属的表。
	if (!bPrepared) Publish(Original);
	else if (HotUpdateRegistry::Read(Paths, ReadBack, Diagnostics)) Publish(ReadBack);
	else bRegistryLoaded = false;
	Report();
	return bLoad && bRegistryLoaded;
}

bool FHotUpdateVersionManager::ParseVersionString(const FString& VersionString, int32& OutMajor, int32& OutMinor, int32& OutPatch, int32& OutBuild)
{
	OutMajor = 0;
	OutMinor = 0;
	OutPatch = 0;
	OutBuild = 0;

	TArray<FString> Parts;
	VersionString.ParseIntoArray(Parts, TEXT("."));

	if (Parts.Num() >= 1) OutMajor = FCString::Atoi(*Parts[0]);
	if (Parts.Num() >= 2) OutMinor = FCString::Atoi(*Parts[1]);
	if (Parts.Num() >= 3) OutPatch = FCString::Atoi(*Parts[2]);
	if (Parts.Num() >= 4) OutBuild = FCString::Atoi(*Parts[3]);

	return Parts.Num() >= 1;
}

int32 FHotUpdateVersionManager::CompareVersions(const FString& A, const FString& B)
{
	int32 MajorA, MinorA, PatchA, BuildA;
	int32 MajorB, MinorB, PatchB, BuildB;

	ParseVersionString(A, MajorA, MinorA, PatchA, BuildA);
	ParseVersionString(B, MajorB, MinorB, PatchB, BuildB);

	if (MajorA != MajorB) return MajorA < MajorB ? -1 : 1;
	if (MinorA != MinorB) return MinorA < MinorB ? -1 : 1;
	if (PatchA != PatchB) return PatchA < PatchB ? -1 : 1;
	if (BuildA != BuildB) return BuildA < BuildB ? -1 : 1;

	return 0;
}
