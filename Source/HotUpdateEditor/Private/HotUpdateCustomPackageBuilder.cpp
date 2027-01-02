// Copyright czm. All Rights Reserved.

#include "HotUpdateCustomPackageBuilder.h"
#include "Adapters/LegacyBuilds.h"
#include "HotUpdatePackageHelper.h"
#include "HotUpdateEditor.h"
#include "HotUpdateUtils.h"
#include "Core/HotUpdateFileUtils.h"
#include "HotUpdateIoStoreBuilder.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "Misc/Paths.h"
#include "Misc/PackageName.h"

FHotUpdateCustomPackageBuilder::FHotUpdateCustomPackageBuilder()
	: bIsBuilding(false)
	, bIsCancelled(false)
{
}

TArray<FString> FHotUpdateCustomPackageBuilder::ResolveUassetPathsForCook() const
{
	TArray<FString> AssetPathsToCook;

	UE_LOG(LogHotUpdateEditor, Log, TEXT("ResolveUassetPathsForCook: UassetFilePaths.Num()=%d"), CurrentConfig.UAssetFilePaths.Num());

	for (const FString& UassetFilePath : CurrentConfig.UAssetFilePaths)
	{
		FString PackageName;
		if (!FPackageName::TryConvertFilenameToLongPackageName(UassetFilePath, PackageName)
			|| !FPackageName::IsValidLongPackageName(PackageName))
		{
			return {};
		}
		AssetPathsToCook.Add(MoveTemp(PackageName));
	}

	return AssetPathsToCook;
}

FHotUpdateCustomPackageResult FHotUpdateCustomPackageBuilder::ExecuteBuild(const FHotUpdateCustomPackageConfig& Config, const TArray<FString>& AssetPathsToCook)
{
	UE_LOG(LogHotUpdateEditor, Log, TEXT("ExecuteBuild 开始 (后台线程)"));

	FHotUpdateCustomPackageResult Result;

	int32 TotalAssetCount = Config.UAssetFilePaths.Num() + Config.NonAssetFilePaths.Num();
	UE_LOG(LogHotUpdateEditor, Log, TEXT("自定义打包: uasset %d 个, 非资产 %d 个"), Config.UAssetFilePaths.Num(), Config.NonAssetFilePaths.Num());

	if (TotalAssetCount == 0)
	{
		Result.bSuccess = false;
		Result.ErrorMessage = TEXT("没有找到可打包的资源");
		return Result;
	}

	// 编译项目
	if (!Config.bSkipBuild)
	{
		UpdateProgress(TEXT("编译项目"), TEXT(""), 0, 0);
		if (!FHotUpdatePackageHelper::CompileProject(Config.Platform))
		{
			Result.bSuccess = false;
			Result.ErrorMessage = TEXT("项目编译失败");
			return Result;
		}
	}
	else
	{
		UE_LOG(LogHotUpdateEditor, Log, TEXT("跳过编译步骤 (bSkipBuild = true)"));
	}

	// Cook uasset 资源：增量模式只 Cook 选中资源，否则全量 Cook
	if (AssetPathsToCook.Num() > 0)
	{
		UpdateProgress(Config.bIncrementalCook ? TEXT("增量 Cook 资源") : TEXT("全量 Cook 资源"), TEXT(""), 0, AssetPathsToCook.Num());
		const bool bCooked = Config.bIncrementalCook
			? FHotUpdatePackageHelper::CookAssets(Config.Platform, AssetPathsToCook, Config.IoStoreConfig.bUseIoStore)
			: FHotUpdatePackageHelper::CookAllAssets(Config.Platform, Config.IoStoreConfig.bUseIoStore, AssetPathsToCook);
		if (!bCooked)
		{
			Result.bSuccess = false;
			Result.ErrorMessage = TEXT("Cook 资源失败");
			return Result;
		}
	}

	// 构建合并的虚拟路径列表和虚拟路径→磁盘路径映射（供 Hash 计算使用）
	TArray<FString> ValidAssetPaths;
	TArray<FString> ValidNonAssetPaths;
	TMap<FString, FString> AllVirtualToDisk;

	FString CookedPlatformDir = FHotUpdatePackageHelper::GetPatchCookedPlatformDir(Config.Platform, Config.IoStoreConfig.bUseIoStore);
	UE_LOG(LogHotUpdateEditor, Log, TEXT("自定义打包: 输入 uasset %d 个, 非资产 %d 个"), Config.UAssetFilePaths.Num(), Config.NonAssetFilePaths.Num());

	// uasset 文件：磁盘路径转虚拟路径（IoStoreBuilder 需要虚拟路径来查找 Cooked 文件）
	for (int32 Index = 0; Index < Config.UAssetFilePaths.Num(); ++Index)
	{
		const FString& UassetPath = Config.UAssetFilePaths[Index];
		if (FPaths::FileExists(*UassetPath))
		{
			const FString& VirtualPath = ResolvedPackages[Index];
			AllVirtualToDisk.Add(VirtualPath, UassetPath);
			ValidAssetPaths.Add(VirtualPath);
		}
		else
		{
			UE_LOG(LogHotUpdateEditor, Warning, TEXT("自定义打包: 跳过不存在的 uasset: %s"), *UassetPath);
		}
	}

	// non-asset 文件：转虚拟路径（与 PatchPackageBuilder 一致）
	for (const FString& NonAssetPath : Config.NonAssetFilePaths)
	{
		if (FPaths::FileExists(*NonAssetPath))
		{
			FString VirtualPath = FHotUpdatePackageHelper::FilePathToContentMountPath(NonAssetPath);
			if (!VirtualPath.IsEmpty())
			{
				AllVirtualToDisk.Add(VirtualPath, NonAssetPath);
				ValidNonAssetPaths.Add(VirtualPath);
				UE_LOG(LogHotUpdateEditor, Log, TEXT("自定义打包: 非资产有效: %s -> %s"), *NonAssetPath, *VirtualPath);
			}
			else
			{
				UE_LOG(LogHotUpdateEditor, Warning, TEXT("自定义打包: 非资产文件无法转虚拟路径，使用原始路径: %s"), *NonAssetPath);
				ValidNonAssetPaths.Add(NonAssetPath);
			}
		}
		else
		{
			UE_LOG(LogHotUpdateEditor, Warning, TEXT("自定义打包: 跳过不存在的非资产文件: %s"), *NonAssetPath);
		}
	}

	UE_LOG(LogHotUpdateEditor, Log, TEXT("自定义打包: 有效 uasset %d 个, 有效非资产 %d 个"), ValidAssetPaths.Num(), ValidNonAssetPaths.Num());

	if (ValidAssetPaths.Num() == 0 && ValidNonAssetPaths.Num() == 0)
	{
		Result.bSuccess = false;
		Result.ErrorMessage = TEXT("没有找到可打包的资源（Cook 后无有效文件）");
		return Result;
	}

	// 计算资源 Hash
	UpdateProgress(TEXT("计算资源 Hash"), TEXT(""), 0, ValidAssetPaths.Num());

	TMap<FString, FString> AssetHashes;
	TMap<FString, int64> AssetSizes;
	
	TArray<FString> AllAssets;
	AllAssets.Append(ValidAssetPaths);
	AllAssets.Append(ValidNonAssetPaths);

	for (int32 i = 0; i < AllAssets.Num(); i++)
	{
		if (bIsCancelled)
		{
			Result.bSuccess = false;
			Result.ErrorMessage = TEXT("构建已取消");
			return Result;
		}

		const FString& AssetPath = AllAssets[i];
		// 虚拟路径通过映射获取磁盘路径，无映射时 fallback 到 GetAssetSourcePath
		const FString* MappedDiskPath = AllVirtualToDisk.Find(AssetPath);
		const FString SourcePath = MappedDiskPath ? *MappedDiskPath : FHotUpdatePackageHelper::GetAssetSourcePath(AssetPath);
		if (!FPaths::FileExists(*SourcePath))
		{
			UE_LOG(LogHotUpdateEditor, Warning, TEXT("自定义打包: 跳过不存在的文件: %s->%s"), *AssetPath, *SourcePath);
			continue;
		}

		if (!SourcePath.IsEmpty())
		{
			AssetHashes.Add(AssetPath, UHotUpdateFileUtils::CalculateFileHash(SourcePath));
			AssetSizes.Add(AssetPath, IFileManager::Get().FileSize(*SourcePath));
		}
		UpdateProgress(TEXT("计算资源 Hash"), AssetPath, i + 1, ValidAssetPaths.Num());
	}

	// 确定输出目录
	FString OutputDir = Config.OutputDirectory.Path;
	if (OutputDir.IsEmpty())
	{
		OutputDir = HotUpdateUtils::GetCustomPackagesRootDir();
	}

	FString PlatformStr = HotUpdateUtils::GetPlatformString(Config.Platform);
	OutputDir = FPaths::Combine(OutputDir, Config.PatchVersion, PlatformStr);
	FPaths::NormalizeDirectoryName(OutputDir);

	IPlatformFile::GetPlatformPhysical().CreateDirectoryTree(*OutputDir);

	Result.OutputDirectory = OutputDir;
	Result.PatchVersion = Config.PatchVersion;
	Result.AssetCount = ValidAssetPaths.Num();

	// 创建 IoStore 容器
	UpdateProgress(TEXT("创建打包容器"), TEXT(""), 0, ValidAssetPaths.Num());

	if (AllAssets.Num() > 0)
	{
		FHotUpdateIoStoreBuilder IoStoreBuilder;

		FHotUpdateIoStoreConfig IoStoreConfig = Config.IoStoreConfig;
		IoStoreConfig.ContainerName = Config.CustomPakName.IsEmpty()
			? FString::Printf(TEXT("%s_%d_P"), *Config.PatchVersion, Config.PakPriority)
			: Config.CustomPakName;

		FString PaksDir = FPaths::Combine(OutputDir, TEXT("Paks"));
		IPlatformFile::GetPlatformPhysical().CreateDirectoryTree(*PaksDir);

		FString PatchOutputPath = FPaths::Combine(PaksDir, IoStoreConfig.ContainerName);

		FHotUpdateIoStoreResult IoStoreResult = IoStoreBuilder.BuildIoStoreContainer(AllAssets, PatchOutputPath, IoStoreConfig, CookedPlatformDir);

		if (!IoStoreResult.bSuccess)
		{
			Result.bSuccess = false;
			Result.ErrorMessage = FString::Printf(TEXT("容器创建失败: %s"), *IoStoreResult.ErrorMessage);
			return Result;
		}

		Result.PatchUtocPath = IoStoreResult.UtocPath;
		Result.PatchSize = IoStoreResult.ContainerSize;

		UE_LOG(LogHotUpdateEditor, Log, TEXT("自定义打包容器创建成功: %s"), *IoStoreResult.UtocPath);
	}
	else
	{
		Result.bSuccess = false;
		Result.ErrorMessage = TEXT("没有找到可打包的资源");
		return Result;
	}

	Result.bSuccess = true;

	UpdateProgress(TEXT("完成"), TEXT(""), 1, 1);

	UE_LOG(LogHotUpdateEditor, Log, TEXT("自定义打包构建成功: %s, %d 个资源, 大小 %lld 字节"),
		*OutputDir, ValidAssetPaths.Num(), Result.PatchSize);

	return Result;
}

void FHotUpdateCustomPackageBuilder::BuildCustomPackageAsync(const FHotUpdateCustomPackageConfig& Config)
{
	UE_LOG(LogHotUpdateEditor, Log, TEXT("BuildCustomPackageAsync 开始调用"));

	check(IsInGameThread());
	FHotUpdateCustomPackageResult Error;
	if (bIsBuilding || !DoesSharedInstanceExist() || !FHotUpdateLegacyBuilds::CanStart())
	{
		Error.ErrorMessage = bIsBuilding ? TEXT("已有构建任务正在进行中") : TEXT("无法启动异步构建");
		OnComplete.Broadcast(Error);
		return;
	}
	bIsBuilding = true;
	bIsCancelled = false;
	CurrentConfig = Config;
	CurrentConfig.bSynchronousMode = false;
	ResolvedPackages = ResolveUassetPathsForCook();
	const bool bInvalid = ResolvedPackages.Num() != Config.UAssetFilePaths.Num();
	if (bInvalid || (ResolvedPackages.IsEmpty() && Config.NonAssetFilePaths.IsEmpty()))
	{
		Error.ErrorMessage = bInvalid ? TEXT("无法解析选中的资产路径") : TEXT("没有找到可打包的资源");
		bIsBuilding = false;
		OnComplete.Broadcast(Error);
		return;
	}
	auto AssetsWithDeps = FHotUpdatePackageHelper::CollectDependenciesAndFilterEngine(ResolvedPackages);
	FHotUpdateLegacyBuilds::Start(AsShared(), [this, Assets = MoveTemp(AssetsWithDeps)]
	{
		return ExecuteBuild(CurrentConfig, Assets);
	}, [this](FHotUpdateCustomPackageResult Result)
	{
		bIsBuilding = false;
		OnComplete.Broadcast(Result);
	});
}

void FHotUpdateCustomPackageBuilder::CancelBuild()
{
	bIsCancelled = true;
}

FHotUpdatePackageProgress FHotUpdateCustomPackageBuilder::GetCurrentProgress() const
{
	FScopeLock Lock(&ProgressCriticalSection);
	return CurrentProgress;
}

void FHotUpdateCustomPackageBuilder::UpdateProgress(const FString& Stage, const FString& CurrentFile, int32 ProcessedFiles, int32 TotalFiles)
{
	{
		FScopeLock Lock(&ProgressCriticalSection);
		HotUpdateProgressHelper::UpdateProgressData(CurrentProgress, Stage, CurrentFile, ProcessedFiles, TotalFiles);
		bProgressDirty = true;
	}
	if (IsInGameThread()) FlushProgress();
}

void FHotUpdateCustomPackageBuilder::FlushProgress()
{
	check(IsInGameThread());
	FHotUpdatePackageProgress Copy;
	{
		FScopeLock Lock(&ProgressCriticalSection);
		if (!bProgressDirty) return;
		Copy = CurrentProgress;
		bProgressDirty = false;
	}
	OnProgress.Broadcast(Copy);
}
