// Copyright czm. All Rights Reserved.

#include "HotUpdatePackageHelper.h"
#include "HotUpdateEditor.h"
#include "HotUpdateUtils.h"
#include "HotUpdateAssetFilter.h"
#include "Core/HotUpdateFileUtils.h"
#include "Cooker/HotUpdateCooker.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/App.h"
#include "Misc/StringBuilder.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "Modules/ModuleManager.h"
#include "Interfaces/IPluginManager.h"

// ==================== 编译和 Cook 函数 ====================

namespace HotUpdateLegacyCook
{
	static EHotUpdateBuildContainerMode Format(bool bUseIoStore)
	{
		return bUseIoStore ? EHotUpdateBuildContainerMode::IoStore : EHotUpdateBuildContainerMode::Pak;
	}

	static bool Report(const FHotUpdateCookResult& Result)
	{
		if (!Result.Tool.Log.IsEmpty())
		{
			UE_LOG(LogHotUpdateEditor, Display, TEXT("%s"), *Result.Tool.Log);
		}
		for (const auto& Diagnostic : Result.Diagnostics)
		{
			UE_LOG(LogHotUpdateEditor, Error, TEXT("Cook [%s] %s: %s %s"), *Diagnostic.Code.ToString(),
				*Diagnostic.ResourceKey, *Diagnostic.Message, *Diagnostic.Remedy);
		}
		return Result.bSuccess;
	}

	static bool Cook(EHotUpdatePlatform Platform, bool bUseIoStore, EHotUpdatePatchCookMode Mode,
		const TArray<FString>& Packages)
	{
		const auto Env = FHotUpdateCookEnvironment::Current();
		FHotUpdateCookRequest Request;
		Request.Platform = static_cast<EHotUpdateBuildPlatform>(Platform);
		Request.Format = Format(bUseIoStore);
		Request.Mode = Mode;
		if (Mode == EHotUpdatePatchCookMode::Full && Packages.IsEmpty())
		{
			return Report(FHotUpdateCooker::CookAll(Env, Request.Platform, Request.Format));
		}
		// 旧 Builder 在游戏线程完成依赖收集；这里只转换挂载路径、检查磁盘文件，不再查资产注册表。
		for (const FString& Name : Packages)
		{
			auto& Entry = Request.Packages.AddDefaulted_GetRef();
			Entry.Key = Name;
			FString Path;
			if (FPackageName::TryConvertLongPackageNameToFilename(Name, Path))
			{
				Path = FPaths::ConvertRelativePathToFull(Path);
				const FString Map = Path + FPackageName::GetMapPackageExtension();
				const FString Asset = Path + FPackageName::GetAssetPackageExtension();
				const bool bMap = FPaths::FileExists(Map);
				if (bMap != FPaths::FileExists(Asset)) Entry.LocalSourcePath = bMap ? Map : Asset;
			}
		}
		return Report(FHotUpdateCooker::Cook(Env, Request));
	}
}

bool FHotUpdatePackageHelper::CompileProject(EHotUpdatePlatform Platform)
{
	const auto Result = FHotUpdateCooker::CompileProject(FHotUpdateCookEnvironment::Current(),
		static_cast<EHotUpdateBuildPlatform>(Platform));
	UE_LOG(LogHotUpdateEditor, Display, TEXT("%s"), *Result.Log);
	return Result.Succeeded();
}

bool FHotUpdatePackageHelper::CookAssets(EHotUpdatePlatform Platform)
{
	return CookAllAssets(Platform, false);
}

bool FHotUpdatePackageHelper::CookAllAssets(EHotUpdatePlatform Platform, bool bUseIoStore, const TArray<FString>& ExpectedPackages)
{
	return HotUpdateLegacyCook::Cook(Platform, bUseIoStore, EHotUpdatePatchCookMode::Full, ExpectedPackages);
}

FString FHotUpdatePackageHelper::GetPatchCookedPlatformDir(EHotUpdatePlatform Platform, bool bUseIoStore)
{
	return FHotUpdateCooker::GetPatchCookedPlatformDir(FHotUpdateBuildPaths(), static_cast<EHotUpdateBuildPlatform>(Platform),
		EHotUpdateBuildTextureFormat::Multi, HotUpdateLegacyCook::Format(bUseIoStore));
}

bool FHotUpdatePackageHelper::CookAssets(EHotUpdatePlatform Platform, const TArray<FString>& AssetsToCook, bool bUseIoStore)
{
	return HotUpdateLegacyCook::Cook(Platform, bUseIoStore, EHotUpdatePatchCookMode::Incremental, AssetsToCook);
}

TArray<FString> FHotUpdatePackageHelper::CollectDependenciesAndFilterEngine(const TArray<FString>& AssetsToCook)
{
	if (AssetsToCook.Num() == 0)
	{
		return TArray<FString>();
	}

	UE_LOG(LogHotUpdateEditor, Display, TEXT("收集依赖: 需要 Cook %d 个资源"), AssetsToCook.Num());

	TArray<FString> AssetsWithDeps;

	FAssetRegistryModule& AssetRegistryModule = FModuleManager::LoadModuleChecked<FAssetRegistryModule>("AssetRegistry");
	IAssetRegistry* AssetRegistry = &AssetRegistryModule.Get();
	if (AssetRegistry)
	{
		// 强制刷新 AssetRegistry 确保依赖信息完整
		AssetRegistry->SearchAllAssets(true);
		AssetRegistry->WaitForCompletion();

		TSet<FString> AssetsSet(AssetsToCook);
		for (const FString& AssetPath : AssetsToCook)
		{
			TSet<FString> Dependencies;
			// 使用 IncludeAll 策略收集所有依赖（包括软引用，如地图中放置的 Actor）
			FHotUpdateAssetFilter::GetDependencies(AssetPath, AssetRegistry, EHotUpdateDependencyStrategy::IncludeAll, Dependencies);

			// 过滤掉引擎资产
			for (const FString& Dep : Dependencies)
			{
				if (!UHotUpdateFileUtils::IsEngineAsset(Dep))
				{
					AssetsSet.Add(Dep);
				}
			}
		}
		AssetsWithDeps = AssetsSet.Array();
	}
	else
	{
		AssetsWithDeps = AssetsToCook;
	}

	UE_LOG(LogHotUpdateEditor, Display, TEXT("收集依赖: 共 %d 个资源 (新增依赖 %d 个)"),
		AssetsWithDeps.Num(), AssetsWithDeps.Num() - AssetsToCook.Num());

	return AssetsWithDeps;
}

// ==================== 路径转换函数实现 ====================

// ==================== 私有辅助函数 ====================

FString FHotUpdatePackageHelper::GetCookedAssetPath(const FString& AssetPath, const FString& CookedPlatformDir)
{
	// 通过引擎挂载点系统获取源文件路径（自动处理 /Game/、/Engine/、插件等所有挂载点）
	FString SourcePath;
	if (!FPackageName::TryConvertLongPackageNameToFilename(AssetPath, SourcePath))
	{
		UE_LOG(LogHotUpdateEditor, Warning, TEXT("GetCookedAssetPath: TryConvertLongPackageNameToFilename 失败: %s"), *AssetPath);
		return TEXT("");
	}

	// 沙盒路径转换：将项目/引擎目录替换为 Cooked 输出目录（保留项目名，与引擎行为一致）
	const FString ProjectDir = FPaths::ConvertRelativePathToFull(FPaths::ProjectDir());
	FString CookedPath;
	if (SourcePath.StartsWith(ProjectDir))
	{
		// 项目插件/资产：Saved/Cooked/{Platform}/{ProjectName}/Plugins/...
		CookedPath = FPaths::Combine(CookedPlatformDir, FString(FApp::GetProjectName()), SourcePath.RightChop(ProjectDir.Len()));
	}
	else
	{
		const FString EngineDir = FPaths::ConvertRelativePathToFull(FPaths::EngineDir());
		if (SourcePath.StartsWith(EngineDir))
		{
			// 引擎插件/资产：Saved/Cooked/{Platform}/Engine/...
			CookedPath = CookedPlatformDir / SourcePath.RightChop(EngineDir.Len());
		}
		else
		{
			UE_LOG(LogHotUpdateEditor, Warning, TEXT("GetCookedAssetPath: 无法确定路径归属: %s"), *SourcePath);
			return TEXT("");
		}
	}

	// 直接检查文件是否存在
	if (FPaths::FileExists(CookedPath))
	{
		return CookedPath;
	}

	// 无扩展名时尝试 .umap / .uasset
	FString BasePath = FPaths::GetPath(CookedPath) / FPaths::GetBaseFilename(CookedPath);
	if (FPaths::FileExists(BasePath + FPackageName::GetMapPackageExtension()))
	{
		return BasePath + FPackageName::GetMapPackageExtension();
	}
	if (FPaths::FileExists(BasePath + FPackageName::GetAssetPackageExtension()))
	{
		return BasePath + FPackageName::GetAssetPackageExtension();
	}

	UE_LOG(LogHotUpdateEditor, Warning, TEXT("GetCookedAssetPath: 文件不存在: %s"), *CookedPath);
	return TEXT("");
}

FString FHotUpdatePackageHelper::GetAssetSourcePath(const FString& AssetPath)
{
	FString Extension = FPaths::GetExtension(AssetPath);

	// 非 UE 资产文件（如 .txt/.json）：直接返回路径，不做存在性检查
	if (!Extension.IsEmpty() && !IsUAssetExtension(Extension))
	{
		return AssetPath;
	}

	// 绝对磁盘路径（含盘符）：直接检查文件存在性
	if (AssetPath.Contains(TEXT(":/")))
	{
		if (FPaths::FileExists(AssetPath))
		{
			return AssetPath;
		}
		UE_LOG(LogHotUpdateEditor, Display, TEXT("GetAssetSourcePath: 绝对路径文件不存在: %s"), *AssetPath);
		return TEXT("");
	}

	// 虚拟路径（Long Package Name）：使用引擎标准 API 查找
	FString Filename;
	if (FPackageName::DoesPackageExist(AssetPath, &Filename))
	{
		return FPaths::ConvertRelativePathToFull(Filename);
	}

	UE_LOG(LogHotUpdateEditor, Display, TEXT("GetAssetSourcePath FAILED: %s"), *AssetPath);
	return TEXT("");
}

FString FHotUpdatePackageHelper::FilePathToLongPackageName(const FString& FileName)
{
	FString Result = FileName;
	FPaths::NormalizeFilename(Result);

	// 方式1：UE 标准 API（适用于已注册的 Mount Point）
	FString LongPackageName;
	if (FPackageName::TryConvertFilenameToLongPackageName(Result, LongPackageName))
	{
		return LongPackageName;
	}

	// 方式2：通过 Mount Point 解析（支持引擎、项目、插件路径）
	TStringBuilder<256> PackageNameRoot, FilePathRoot, RelPath;
	if (FPackageName::TryGetMountPointForPath(Result, PackageNameRoot, FilePathRoot, RelPath))
	{
		FString AssetPath = FString(PackageNameRoot) + FString(RelPath);
		// 移除扩展名，返回 Long Package Name 格式
		AssetPath.RemoveFromEnd(FPackageName::GetAssetPackageExtension());
		AssetPath.RemoveFromEnd(FPackageName::GetMapPackageExtension());
		return AssetPath;
	}

	UE_LOG(LogHotUpdateEditor, Warning, TEXT("FilePathToLongPackageName: 无法解析资产路径: %s"), *Result);
	return Result;
}

FString FHotUpdatePackageHelper::FilePathToContentMountPath(const FString& FileName)
{
	FString Result = FileName;
	FPaths::NormalizeFilename(Result);

	// 检查是否在项目 Content 目录下
	FString ProjectContentDir = FPaths::ConvertRelativePathToFull(FPaths::ProjectContentDir());
	FPaths::NormalizeFilename(ProjectContentDir);
	if (!ProjectContentDir.EndsWith(TEXT("/")))
	{
		ProjectContentDir += TEXT("/");
	}

	if (Result.StartsWith(ProjectContentDir))
	{
		FString RelativePath = Result.RightChop(ProjectContentDir.Len());
		// 返回虚拟路径格式: /Game/{RelativePath}（不含扩展名）
		FString VirtualPath = TEXT("/Game/") + RelativePath;
		VirtualPath.RemoveFromEnd(FPackageName::GetAssetPackageExtension());
		VirtualPath.RemoveFromEnd(FPackageName::GetMapPackageExtension());
		// 对于非资产文件（如 .txt），保留扩展名，因为后续 IoStoreBuilder 会正确处理
		return VirtualPath;
	}

	UE_LOG(LogHotUpdateEditor, Warning, TEXT("FilePathToContentMountPath: 文件不在项目 Content 目录: %s"), *Result);
	return TEXT("");
}

FString FHotUpdatePackageHelper::GetAssetPakMountPath(const FString& AssetPath)
{
	// 通过引擎挂载点系统获取源文件路径
	FString SourcePath;
	if (!FPackageName::TryConvertLongPackageNameToFilename(AssetPath, SourcePath))
	{
		UE_LOG(LogHotUpdateEditor, Warning, TEXT("GetAssetPakMountPath: TryConvertLongPackageNameToFilename 失败: %s"), *AssetPath);
		return TEXT("");
	}

	// 将源文件路径转换为 Pak 内部路径 ../../../ 格式
	const FString EngineDir = FPaths::ConvertRelativePathToFull(FPaths::EngineDir());
	const FString ProjectDir = FPaths::ConvertRelativePathToFull(FPaths::ProjectDir());

	FString Result;
	if (SourcePath.StartsWith(EngineDir))
	{
		Result = TEXT("../../../Engine/") + SourcePath.RightChop(EngineDir.Len());
	}
	else if (SourcePath.StartsWith(ProjectDir))
	{
		Result = FString::Printf(TEXT("../../../%s/"), FApp::GetProjectName()) + SourcePath.RightChop(ProjectDir.Len());
	}
	else
	{
		UE_LOG(LogHotUpdateEditor, Warning, TEXT("GetAssetPakMountPath: 无法确定路径归属: %s"), *SourcePath);
		return TEXT("");
	}

	FPaths::NormalizeFilename(Result);
	return Result;
}

// ==================== 辅助判断函数实现 ====================

bool FHotUpdatePackageHelper::IsExternalAsset(const FString& AssetPath)
{
	if (FPackageName::IsScriptPackage(AssetPath) || FPackageName::IsMemoryPackage(AssetPath))
	{
		return true;
	}
	if (AssetPath.Contains(FPackagePath::GetExternalActorsFolderName()) || AssetPath.Contains(FPackagePath::GetExternalObjectsFolderName()))
	{
		return true;
	}
	return false;
}

bool FHotUpdatePackageHelper::IsValidPackagePath(const FString& AssetPath)
{
	// 排除外部资产
	if (IsExternalAsset(AssetPath))
	{
		return false;
	}

	FString Extension = FPaths::GetExtension(AssetPath);

	// 虚拟路径（无扩展名）：用引擎标准 API 验证路径格式和挂载点
	if (Extension.IsEmpty())
	{
		return FPackageName::IsValidLongPackageName(AssetPath, false);
	}

	// 磁盘路径：需有 .uasset/.umap 扩展名
	if (!IsUAssetExtension(Extension))
	{
		return false;
	}

	FString LongPackageName;
	return FPackageName::TryConvertFilenameToLongPackageName(AssetPath, LongPackageName);
}

// ==================== 资产类型判断函数实现 ====================

bool FHotUpdatePackageHelper::IsUAssetExtension(const FString& Extension)
{
	return FPackageName::IsPackageExtension(*Extension);
}

bool FHotUpdatePackageHelper::IsUAssetFile(const FString& FilePath)
{
	// 使用引擎标准 API 检查磁盘文件扩展名
	if (FPackageName::IsPackageFilename(FilePath))
	{
		return true;
	}
	// 虚拟路径（无扩展名，以 / 开头）是 UE 资产
	FString Extension = FPaths::GetExtension(FilePath);
	return Extension.IsEmpty() && FilePath.StartsWith(TEXT("/"));
}

// ==================== 新增路径转换函数实现 ====================

FString FHotUpdatePackageHelper::NormalizeAssetPath(const FString& Path)
{
	FString Result = Path;
	Result.TrimStartAndEndInline();

	if (Result.IsEmpty())
	{
		return Result;
	}

	// 已是虚拟路径（以 / 开头）
	if (Result.StartsWith(TEXT("/")))
	{
		return Result;
	}

	// 绝对磁盘路径（含盘符）：尝试转换为 Long Package Name
	if (Result.Contains(TEXT(":/")))
	{
		return FilePathToLongPackageName(Result);
	}

	// 相对路径：添加 /Game/ 前缀
	return TEXT("/Game/") + Result;
}

FString FHotUpdatePackageHelper::VirtualPathToDiskPath(const FString& VirtualPath)
{
	FString Result = VirtualPath;
	FPaths::NormalizeFilename(Result);

	// 1. 转换长包名路径（/Game/、/Engine/、/PluginName/ 等）
	FString DiskPath;
	if (FPackageName::TryConvertLongPackageNameToFilename(Result, DiskPath))
	{
		DiskPath = FPaths::ConvertRelativePathToFull(DiskPath);
		FPaths::NormalizeFilename(DiskPath);
		return DiskPath;
	}

	// 2. Pak 挂载路径 ../../../Engine/... 或 ../../../ProjectName/...
	if (Result.StartsWith(TEXT("../../../")))
	{
		FString PakRelative = Result.RightChop(9); // 去掉 "../../../"

		// 引擎路径: ../../../Engine/Content/... → /Engine/...
		if (PakRelative.StartsWith(TEXT("Engine/Content/")))
		{
			FString PackagePath = TEXT("/Engine/") + PakRelative.RightChop(15); // 去掉 "Engine/Content/"
			if (FPackageName::TryConvertLongPackageNameToFilename(PackagePath, DiskPath))
			{
				return FPaths::ConvertRelativePathToFull(DiskPath);
			}
		}

		// 项目路径: ../../../ProjectName/Content/... → /Game/...
		FString ProjectPrefix = FString::Printf(TEXT("%s/Content/"), FApp::GetProjectName());
		if (PakRelative.StartsWith(ProjectPrefix))
		{
			FString PackagePath = TEXT("/Game/") + PakRelative.RightChop(ProjectPrefix.Len());
			if (FPackageName::TryConvertLongPackageNameToFilename(PackagePath, DiskPath))
			{
				return FPaths::ConvertRelativePathToFull(DiskPath);
			}
		}

		UE_LOG(LogHotUpdateEditor, Warning, TEXT("VirtualPathToDiskPath: 无法识别的 Pak 挂载路径: %s"), *VirtualPath);
		return TEXT("");
	}

	// 3. 相对路径，相对于项目目录
	if (FPaths::IsRelative(Result))
	{
		Result = FPaths::ProjectDir() + Result;
		Result = FPaths::ConvertRelativePathToFull(Result);
		FPaths::NormalizeFilename(Result);
		return Result;
	}

	// 4. 已是绝对路径
	FPaths::NormalizeFilename(Result);
	return Result;
}

// ==================== 平台目录函数实现 ====================

FString FHotUpdatePackageHelper::GetCookedPlatformDir(const EHotUpdatePlatform Platform)
{
	return GetCookedPlatformDir(Platform, EHotUpdateAndroidTextureFormat::Multi);
}

FString FHotUpdatePackageHelper::GetCookedPlatformDir(const EHotUpdatePlatform Platform, const EHotUpdateAndroidTextureFormat AndroidTextureFormat)
{
	return HotUpdateUtils::GetCookedPlatformDir(Platform, AndroidTextureFormat);
}
