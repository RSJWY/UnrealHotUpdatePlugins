// Copyright czm. All Rights Reserved.

#include "HotUpdatePatchPackageBuilder.h"
#include "Adapters/LegacyBuilds.h"
#include "HotUpdatePackageHelper.h"
#include "HotUpdateAssetFilter.h"
#include "HotUpdateUtils.h"
#include "Kismet/BlueprintFunctionLibrary.h"
#include "Core/HotUpdateFileUtils.h"
#include "HotUpdateEditor.h"
#include "HotUpdateIoStoreBuilder.h"
#include "HotUpdatePackagingSettingsHelper.h"
#include "HotUpdateVersionManager.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "HAL/PlatformFileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Optional.h"
#include "Misc/Paths.h"
#include "Serialization/JsonSerializer.h"
#include "Snapshot/SourceSnapshotReader.h"

FHotUpdatePatchPackageBuilder::FHotUpdatePatchPackageBuilder()
	: bIsBuilding(false)
	, bIsCancelled(false)
{
}

FHotUpdatePatchPackageResult FHotUpdatePatchPackageBuilder::BuildPatchPackage(const FHotUpdatePatchPackageConfig& Config)
{
	UE_LOG(LogHotUpdateEditor, Log, TEXT("BuildPatchPackage (同步) 开始调用"));

	check(IsInGameThread());
	if (bIsBuilding) return MakeErrorResult(TEXT("已有构建任务正在进行中"));
	CurrentConfig = Config;
	CurrentConfig.bSynchronousMode = true;
	bIsBuilding = true;
	bIsCancelled = false;
	FPatchBuildContext Ctx;
	auto Result = PrepareChanges(Ctx) && ResolveIncrementalCook(Ctx)
		? ExecuteBuild(Ctx) : MoveTemp(CurrentResult);
	bIsBuilding = false;
	return Result;
}

bool FHotUpdatePatchPackageBuilder::PrepareChanges(FPatchBuildContext& Ctx)
{
	CurrentResult = FHotUpdatePatchPackageResult();
	if (StopIfCancelled() || !PrepareBuild(Ctx)) return false;
	return !StopIfCancelled() && ComputeChanges(Ctx);
}

bool FHotUpdatePatchPackageBuilder::ResolveIncrementalCook(FPatchBuildContext& Ctx)
{
	check(IsInGameThread());
	if (StopIfCancelled()) return false;
	if (Ctx.IncrementalCookPackages.IsEmpty()) return true;

	auto AssetsWithDeps = FHotUpdatePackageHelper::CollectDependenciesAndFilterEngine(Ctx.IncrementalCookPackages);
	if (StopIfCancelled()) return false;
	if (AssetsWithDeps.IsEmpty())
	{
		// CookAssets 的空集合指定全量 Cook，不能用来表示增量依赖采集失败。
		CurrentResult = MakeErrorResult(TEXT("增量 Cook 依赖收集结果为空"));
		return false;
	}
	Ctx.IncrementalCookPackages = MoveTemp(AssetsWithDeps);
	return true;
}

FHotUpdatePatchPackageResult FHotUpdatePatchPackageBuilder::ExecuteBuild(FPatchBuildContext& Ctx)
{
	if (StopIfCancelled()) return CurrentResult;
	const auto& AssetsWithDeps = Ctx.IncrementalCookPackages;
	if (!AssetsWithDeps.IsEmpty())
	{
		UpdateProgress(TEXT("增量 Cook 资源"), TEXT(""), 0, AssetsWithDeps.Num());
		if (StopIfCancelled()) return CurrentResult;
		if (!FHotUpdatePackageHelper::CookAssets(CurrentConfig.Platform, AssetsWithDeps, CurrentConfig.IoStoreConfig.bUseIoStore))
		{
			UE_LOG(LogHotUpdateEditor, Warning, TEXT("增量 Cook 失败"));
			return MakeErrorResult(TEXT("Cook 资源失败"));
		}
		if (StopIfCancelled()) return CurrentResult;
	}

	// 阶段3: 确定输出目录、创建 Patch 容器
	if (!CreatePatchContainer(Ctx))
	{
		return CurrentResult;
	}

	// 阶段4: 解析基础容器、生成 Manifest、注册版本
	FHotUpdatePatchPackageResult Result;
	if (StopIfCancelled() || !BuildAndRegisterManifest(Ctx, Result))
	{
		return CurrentResult;
	}

	UpdateProgress(TEXT("完成"), TEXT(""), 1, 1);

	return Result;
}

void FHotUpdatePatchPackageBuilder::BuildPatchPackageAsync(const FHotUpdatePatchPackageConfig& Config)
{
	StartPatchAsync(Config, [this](FString& Error) { return CollectAssets(Error); });
}

void FHotUpdatePatchPackageBuilder::StartPatchAsync(const FHotUpdatePatchPackageConfig& Config,
	TFunctionRef<bool(FString&)> Collect)
{
	check(IsInGameThread());
	if (bIsBuilding || !DoesSharedInstanceExist() || !FHotUpdateLegacyBuilds::CanStart())
	{
		OnComplete.Broadcast(MakeErrorResult(bIsBuilding ? TEXT("已有构建任务正在进行中") : TEXT("无法启动异步构建")));
		return;
	}
	bIsBuilding = true;
	bIsCancelled = false;
	CurrentConfig = Config;
	CurrentConfig.bSynchronousMode = false;
	const auto Finish = [this](FHotUpdatePatchPackageResult Result)
	{
		bIsBuilding = false;
		OnComplete.Broadcast(Result);
	};
	FString Error;
	if (!Collect(Error)) return Finish(MakeErrorResult(Error));
	if (StopIfCancelled()) return Finish(MoveTemp(CurrentResult));

	auto Ctx = MakeShared<FPatchBuildContext>();
	FHotUpdateLegacyBuilds::Start(AsShared(),
		[this, Ctx]() -> TOptional<FHotUpdatePatchPackageResult>
		{
			if (!PrepareChanges(*Ctx)) return MoveTemp(CurrentResult);
			// 只有非空增量根包需要切回 GT；其余路径在本线程直接结束。
			if (!Ctx->IncrementalCookPackages.IsEmpty()) return {};
			return ExecuteBuild(*Ctx);
		},
		[this, Ctx, Finish](TOptional<FHotUpdatePatchPackageResult> Result)
		{
			if (Result.IsSet()) return Finish(MoveTemp(Result.GetValue()));
			// 首段已 Join。保持构建中状态，采集完依赖再启动后段，不让后台等待 GT。
			if (!ResolveIncrementalCook(*Ctx)) return Finish(MoveTemp(CurrentResult));
			if (!FHotUpdateLegacyBuilds::CanStart()) return Finish(MakeErrorResult(TEXT("无法启动异步构建")));
			FHotUpdateLegacyBuilds::Start(AsShared(), [this, Ctx] { return ExecuteBuild(*Ctx); }, Finish);
		});
}

void FHotUpdatePatchPackageBuilder::CancelBuild()
{
	bIsCancelled = true;
}

bool FHotUpdatePatchPackageBuilder::StopIfCancelled()
{
	if (!bIsCancelled) return false;
	CurrentResult = MakeErrorResult(TEXT("构建已取消"));
	return true;
}

bool FHotUpdatePatchPackageBuilder::ValidateConfig(const FHotUpdatePatchPackageConfig& Config, FString& OutErrorMessage)
{
	return LoadBaseFileManifest(Config, nullptr, OutErrorMessage);
}

bool FHotUpdatePatchPackageBuilder::LoadBaseFileManifest(const FHotUpdatePatchPackageConfig& Config,
	FPatchBuildContext* OutContext, FString& OutErrorMessage)
{
	OutErrorMessage.Reset();
	if (Config.PatchVersion.IsEmpty())
	{
		OutErrorMessage = TEXT("更新包版本号不能为空");
		return false;
	}

	// 热更新打包需要基础版本相关配置
	if (Config.BaseVersion.IsEmpty())
	{
		OutErrorMessage = TEXT("基础版本号不能为空");
		return false;
	}

	if (Config.BaseFileManifestPath.FilePath.IsEmpty())
	{
		OutErrorMessage = TEXT("基础版本 Manifest 路径不能为空");
		return false;
	}

	if (!FPaths::FileExists(Config.BaseFileManifestPath.FilePath))
	{
		OutErrorMessage = FString::Printf(TEXT("基础版本 Manifest 文件不存在: %s"), *Config.BaseFileManifestPath.FilePath);
		return false;
	}

	FHotUpdateSnapshotReadOptions Options;
	Options.Mode = EHotUpdateSnapshotReadMode::Build;
	Options.ExpectedVersion = Config.BaseVersion;
	Options.ExpectedPlatform = HotUpdateUtils::GetPlatformString(Config.Platform);
	Options.bReadExtension = OutContext != nullptr; // 独立校验只依赖主清单，扩展不能使无效基线通过。
	if (Options.ExpectedPlatform.IsEmpty())
	{
		OutErrorMessage = TEXT("无法确定基准清单的目标平台");
		return false;
	}

	const auto Read = FHotUpdateSourceSnapshotReader::Read(Config.BaseFileManifestPath.FilePath, Options);
	for (const auto& Diagnostic : Read.Diagnostics)
	{
		if (Diagnostic.Severity == EHotUpdateDiagnosticSeverity::Error)
		{
			OutErrorMessage = FString::Printf(TEXT("[%s] %s %s %s"), *Diagnostic.Code.ToString(),
				*Diagnostic.ResourceKey, *Diagnostic.Message, *Diagnostic.Remedy);
			return false;
		}
		if (Diagnostic.Severity == EHotUpdateDiagnosticSeverity::Warning)
		{
			UE_LOG(LogHotUpdateEditor, Warning, TEXT("LoadBaseFileManifest [%s] %s"),
				*Diagnostic.Code.ToString(), *Diagnostic.Message);
		}
	}
	if (!Read.bSuccess || !Read.Manifest || !Read.Snapshot.IsComplete() || Read.Snapshot.Entries.IsEmpty())
	{
		OutErrorMessage = TEXT("基准清单缺少完整的源记录或容器信息");
		return false;
	}
	if (!OutContext)
	{
		return true;
	}

	OutContext->BaseManifest = Read.Manifest;
	OutContext->ActualBaseVersion = Read.Snapshot.Version;
	FHotUpdateBaseManifestData& Data = OutContext->BaseManifestData;
	Data.AssetFormat = Read.AssetFormat;
	for (const auto& Source : Read.Snapshot.Entries)
	{
		const bool bPackage = Source.Kind == EHotUpdateSourceKind::Package;
		(bPackage ? Data.AssetHashes : Data.NonAssetHashes).Add(Source.Key, Source.SourceHash);
		(bPackage ? Data.AssetSizes : Data.NonAssetSizes).Add(Source.Key, Source.SourceBytes);
	}
	UE_LOG(LogHotUpdateEditor, Display, TEXT("LoadBaseFileManifest: 加载 %d 个资产, %d 个非资产文件"),
		Data.AssetHashes.Num(), Data.NonAssetHashes.Num());
	return true;
}

bool FHotUpdatePatchPackageBuilder::CollectAssets( FString& OutErrorMessage)
{
	// 已经收集了
	if (CurrentConfig.AssetPaths.Num() > 0)
	{
		return true;
	}
	FHotUpdatePackagingSettingsResult SettingsResult = FHotUpdatePackagingSettingsHelper::ParsePackagingSettings(true);
	if (SettingsResult.Errors.Num() > 0)
	{
		OutErrorMessage = FString::Join(SettingsResult.Errors, TEXT("\n"));
		return false;
	}
	CurrentConfig.AssetPaths = SettingsResult.AssetPaths;
	CurrentConfig.NonAssetPaths = SettingsResult.NonAssetPaths;
	
	return true;
}

bool FHotUpdatePatchPackageBuilder::ComputeDiff(
	const TArray<FString>& CurrentAssets,
	const TMap<FString, FString>& CurrentHashes,
	const TMap<FString, int64>& CurrentSizes,
	const TMap<FString, FString>& BaseHashes,
	const TMap<FString, int64>& BaseSizes,
	TArray<FString>& OutChangedAssets,
	FHotUpdateDiffReport& OutReport)
{
	UE_LOG(LogHotUpdateEditor, Display, TEXT("ComputeDiff: CurrentAssets.Num=%d, CurrentHashes.Num=%d, BaseHashes.Num=%d"), CurrentAssets.Num(), CurrentHashes.Num(), BaseHashes.Num());

	// 使用公共差异计算函数
	HotUpdateUtils::CalculateAssetDiff(CurrentAssets, CurrentHashes, CurrentSizes, BaseHashes, BaseSizes, OutChangedAssets, OutReport);

	UE_LOG(LogHotUpdateEditor, Display, TEXT("ComputeDiff: Added=%d, Modified=%d, Deleted=%d, Unchanged=%d"), 
		OutReport.AddedAssets.Num(), OutReport.ModifiedAssets.Num(), OutReport.DeletedAssets.Num(), OutReport.UnchangedAssets.Num());

	return true;
}

bool FHotUpdatePatchPackageBuilder::GenerateManifest(
	const FString& ManifestPath,
	const FString& PatchUtocPath,
	const FString& PatchUcasPath,
	const FHotUpdateDiffReport& DiffReport,
	const FString& AssetFormat,
	const TArray<FHotUpdateContainerInfo>& BaseContainers) const
{
	TSharedPtr<FJsonObject> RootObject = MakeShareable(new FJsonObject);

	// 包类型
	RootObject->SetNumberField(TEXT("packageKind"), static_cast<int32>(EHotUpdatePackageKind::Patch));

	// 版本信息
	TSharedPtr<FJsonObject> VersionInfo = MakeShareable(new FJsonObject);

	TArray<FString> VersionParts;
	CurrentConfig.PatchVersion.ParseIntoArray(VersionParts, TEXT("."));
	
	VersionInfo->SetStringField(TEXT("version"), CurrentConfig.PatchVersion);
	VersionInfo->SetStringField(TEXT("platform"), HotUpdateUtils::GetPlatformString(CurrentConfig.Platform));
	VersionInfo->SetNumberField(TEXT("timestamp"), FDateTime::Now().ToUnixTimestamp());
	if (!AssetFormat.IsEmpty())
	{
		VersionInfo->SetStringField(TEXT("assetFormat"), AssetFormat);
	}

	RootObject->SetObjectField(TEXT("version"), VersionInfo);

	// 基础版本
	RootObject->SetStringField(TEXT("baseVersion"), CurrentConfig.BaseVersion);

	// 差异摘要
	TSharedPtr<FJsonObject> DiffSummary = MakeShareable(new FJsonObject);
	DiffSummary->SetNumberField(TEXT("addedCount"), DiffReport.AddedAssets.Num());
	DiffSummary->SetNumberField(TEXT("modifiedCount"), DiffReport.ModifiedAssets.Num());
	DiffSummary->SetNumberField(TEXT("deletedCount"), DiffReport.DeletedAssets.Num());
	DiffSummary->SetNumberField(TEXT("unchangedCount"), DiffReport.UnchangedAssets.Num());
	RootObject->SetObjectField(TEXT("diffSummary"), DiffSummary);
	
	// 容器文件列表
	TArray<TSharedPtr<FJsonValue>> ContainersArray;

	// 1. 先添加基础版本容器（全量热更新模式）
	for (const FHotUpdateContainerInfo& BaseContainer : BaseContainers)
	{
		TSharedPtr<FJsonObject> BaseContainerObj = MakeShareable(new FJsonObject);
		BaseContainerObj->SetStringField(TEXT("containerName"), BaseContainer.ContainerName);

		UHotUpdateFileUtils::WriteContainerFilesToJson(*BaseContainerObj, BaseContainer);
		BaseContainerObj->SetStringField(TEXT("containerType"), BaseContainer.UtocFile.Path.IsEmpty() ? TEXT("patch_pak") : TEXT("patch"));
		BaseContainerObj->SetStringField(TEXT("originVersion"), BaseContainer.OriginVersion);
		ContainersArray.Add(MakeShareable(new FJsonValueObject(BaseContainerObj)));
	}

	// 添加当前 Patch 容器

	if (!PatchUtocPath.IsEmpty() && FPaths::FileExists(*PatchUtocPath))
	{
		TSharedPtr<FJsonObject> PatchContainerObj = MakeShareable(new FJsonObject);

			FString ContainerName = FString::Printf(TEXT("Patch_%s_P"), *CurrentConfig.PatchVersion);
		PatchContainerObj->SetStringField(TEXT("containerName"), ContainerName);

		if (PatchUtocPath.EndsWith(TEXT(".pak")))
		{
			// 传统 .pak 格式
			FString PakFileName = FPaths::GetCleanFilename(PatchUtocPath);
			PatchContainerObj->SetStringField(TEXT("pakPath"), TEXT("Paks/") + PakFileName);
			PatchContainerObj->SetNumberField(TEXT("pakSize"), IFileManager::Get().FileSize(*PatchUtocPath));
			PatchContainerObj->SetStringField(TEXT("pakHash"), UHotUpdateFileUtils::CalculateFileHash(PatchUtocPath));
			PatchContainerObj->SetStringField(TEXT("containerType"), TEXT("patch_pak"));
		}
		else
		{
			// IoStore 格式
			const FString PakPath = FPaths::ChangeExtension(PatchUtocPath, TEXT("pak"));
			if (!FPaths::FileExists(PakPath) || !FPaths::FileExists(PatchUcasPath))
			{
				UE_LOG(LogHotUpdateEditor, Error, TEXT("IoStore 容器缺少同名 .pak 或 .ucas: %s"), *PatchUtocPath);
				return false;
			}
			PatchContainerObj->SetStringField(TEXT("pakPath"), TEXT("Paks/") + FPaths::GetCleanFilename(PakPath));
			PatchContainerObj->SetNumberField(TEXT("pakSize"), IFileManager::Get().FileSize(*PakPath));
			PatchContainerObj->SetStringField(TEXT("pakHash"), UHotUpdateFileUtils::CalculateFileHash(PakPath));
			FString UtocFileName = FPaths::GetCleanFilename(PatchUtocPath);
			PatchContainerObj->SetStringField(TEXT("utocPath"), TEXT("Paks/") + UtocFileName);
			PatchContainerObj->SetNumberField(TEXT("utocSize"), IFileManager::Get().FileSize(*PatchUtocPath));
			PatchContainerObj->SetStringField(TEXT("utocHash"), UHotUpdateFileUtils::CalculateFileHash(PatchUtocPath));

			PatchContainerObj->SetStringField(TEXT("ucasPath"), TEXT("Paks/") + FPaths::GetCleanFilename(PatchUcasPath));
			PatchContainerObj->SetNumberField(TEXT("ucasSize"), IFileManager::Get().FileSize(*PatchUcasPath));
			PatchContainerObj->SetStringField(TEXT("ucasHash"), UHotUpdateFileUtils::CalculateFileHash(PatchUcasPath));
			PatchContainerObj->SetStringField(TEXT("containerType"), TEXT("patch"));
		}

		PatchContainerObj->SetStringField(TEXT("originVersion"), CurrentConfig.PatchVersion);
		ContainersArray.Add(MakeShareable(new FJsonValueObject(PatchContainerObj)));
	}

	RootObject->SetArrayField(TEXT("containers"), ContainersArray);

	// 注意: 不生成 files 字段，客户端只关心需要下载的容器文件
	// files 信息仅供编辑器端差异计算使用，存储在单独的 fileManifest 文件中

	// 序列化客户端 manifest
	FString OutputString;
	TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&OutputString);
	FJsonSerializer::Serialize(RootObject.ToSharedRef(), Writer);

	if (!FFileHelper::SaveStringToFile(OutputString, *ManifestPath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
	{
		return false;
	}

	// 生成编辑器端 fileManifest（包含 files 信息，用于差异计算）
	FString FileManifestPath = FPaths::Combine(FPaths::GetPath(ManifestPath), TEXT("filemanifest.json"));

	TSharedPtr<FJsonObject> FileManifestObj = MakeShareable(new FJsonObject);
	FileManifestObj->SetNumberField(TEXT("packageKind"), static_cast<int32>(EHotUpdatePackageKind::Patch));
	FileManifestObj->SetObjectField(TEXT("version"), VersionInfo);
	FileManifestObj->SetStringField(TEXT("baseVersion"), CurrentConfig.BaseVersion);

	FileManifestObj->SetObjectField(TEXT("diffSummary"), DiffSummary);
	FileManifestObj->SetArrayField(TEXT("containers"), ContainersArray);

	// 收集所有资源路径（从 DiffReport 推导），filemanifest 需要全量文件作为链式热更的 diff 基线
	TSet<FString> AllAssetPaths;
	TMap<FString, const FHotUpdateAssetDiff*> AssetDiffMap;

	for (const FHotUpdateAssetDiff& Diff : DiffReport.AddedAssets)
	{
		AllAssetPaths.Add(Diff.AssetPath);
		AssetDiffMap.Add(Diff.AssetPath, &Diff);
	}
	for (const FHotUpdateAssetDiff& Diff : DiffReport.ModifiedAssets)
	{
		AllAssetPaths.Add(Diff.AssetPath);
		AssetDiffMap.Add(Diff.AssetPath, &Diff);
	}
	for (const FHotUpdateAssetDiff& Diff : DiffReport.UnchangedAssets)
	{
		AllAssetPaths.Add(Diff.AssetPath);
		AssetDiffMap.Add(Diff.AssetPath, &Diff);
	}

	TArray<TSharedPtr<FJsonValue>> FilesArray;

	for (const FString& AssetPath : AllAssetPaths)
	{
		TSharedPtr<FJsonObject> FileObj = MakeShareable(new FJsonObject);
		FileObj->SetStringField(TEXT("filePath"), AssetPath);

		const FHotUpdateAssetDiff* Diff = AssetDiffMap.FindRef(AssetPath);
		if (Diff)
		{
			if (Diff->ChangeType == EHotUpdateFileChangeType::Added || Diff->ChangeType == EHotUpdateFileChangeType::Modified)
			{
				FileObj->SetStringField(TEXT("fileHash"), Diff->NewHash);
				FileObj->SetNumberField(TEXT("fileSize"), Diff->NewSize);
				FileObj->SetStringField(TEXT("source"), TEXT("patch"));
			}
			else if (Diff->ChangeType == EHotUpdateFileChangeType::Unchanged)
			{
				FileObj->SetStringField(TEXT("fileHash"), Diff->OldHash);
				FileObj->SetNumberField(TEXT("fileSize"), Diff->OldSize);
				FileObj->SetStringField(TEXT("source"), TEXT("base"));
			}
		}

		FileObj->SetBoolField(TEXT("isCompressed"), CurrentConfig.IoStoreConfig.CompressionFormat != TEXT("None"));
		FilesArray.Add(MakeShareable(new FJsonValueObject(FileObj)));
	}

	FileManifestObj->SetArrayField(TEXT("files"), FilesArray);

	// 序列化 fileManifest
	FString FileManifestString;
	TSharedRef<TJsonWriter<>> FileWriter = TJsonWriterFactory<>::Create(&FileManifestString);
	FJsonSerializer::Serialize(FileManifestObj.ToSharedRef(), FileWriter);

	return FFileHelper::SaveStringToFile(FileManifestString, *FileManifestPath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
}

void FHotUpdatePatchPackageBuilder::UpdateProgress(
	const FString& Stage,
	const FString& CurrentFile,
	int32 ProcessedFiles,
	int32 TotalFiles)
{
	{
		FScopeLock Lock(&ProgressCriticalSection);
		HotUpdateProgressHelper::UpdateProgressData(CurrentProgress, Stage, CurrentFile, ProcessedFiles, TotalFiles);
		bProgressDirty = true;
	}
	if (IsInGameThread()) FlushProgress();
}

FHotUpdateDiffReport FHotUpdatePatchPackageBuilder::MergeDiffReports(
	const FHotUpdateDiffReport& AssetReport,
	const FHotUpdateDiffReport& NonAssetReport,
	const FString& BaseVersion,
	const FString& TargetVersion)
{
	FHotUpdateDiffReport Result;
	Result.BaseVersion = BaseVersion;
	Result.TargetVersion = TargetVersion;

	Result.AddedAssets = AssetReport.AddedAssets;
	Result.AddedAssets.Append(NonAssetReport.AddedAssets);

	Result.ModifiedAssets = AssetReport.ModifiedAssets;
	Result.ModifiedAssets.Append(NonAssetReport.ModifiedAssets);

	Result.DeletedAssets = AssetReport.DeletedAssets;
	Result.DeletedAssets.Append(NonAssetReport.DeletedAssets);

	Result.UnchangedAssets = AssetReport.UnchangedAssets;
	Result.UnchangedAssets.Append(NonAssetReport.UnchangedAssets);

	return Result;
}

FHotUpdatePatchPackageResult FHotUpdatePatchPackageBuilder::MakeErrorResult(const FString& ErrorMessage)
{
	FHotUpdatePatchPackageResult Result;
	Result.bSuccess = false;
	Result.ErrorMessage = ErrorMessage;
	return Result;
}

// === BuildPatchPackage 阶段函数实现 ===

bool FHotUpdatePatchPackageBuilder::PrepareBuild(FPatchBuildContext& Ctx)
{
	// 兼容目录迁移后面板或配置中缓存的旧基线路径
	if (!CurrentConfig.BaseFileManifestPath.FilePath.IsEmpty()
		&& !FPaths::FileExists(CurrentConfig.BaseFileManifestPath.FilePath))
	{
		const FString RemappedPath = HotUpdateUtils::RemapLegacyBuildPath(CurrentConfig.BaseFileManifestPath.FilePath);
		if (FPaths::FileExists(RemappedPath))
		{
			UE_LOG(LogHotUpdateEditor, Log, TEXT("基础版本清单已迁移到新目录，自动更新路径: %s"), *RemappedPath);
			CurrentConfig.BaseFileManifestPath.FilePath = RemappedPath;
		}
	}

	// 在编译和全量 Cook 前阻断无效基线。源记录和继承容器来自同一份已校验的输入。
	UpdateProgress(TEXT("加载基础版本"), TEXT(""), 0, 0);
	FString ErrorMessage;
	if (!LoadBaseFileManifest(CurrentConfig, &Ctx, ErrorMessage))
	{
		UE_LOG(LogHotUpdateEditor, Error, TEXT("配置验证失败: %s"), *ErrorMessage);
		CurrentResult = MakeErrorResult(ErrorMessage);
		return false;
	}

	// 编译项目：确保 Cook 使用最新的游戏代码
	if (!CurrentConfig.bSkipBuild)
	{
		UpdateProgress(TEXT("编译项目"), TEXT(""), 0, 0);
		if (StopIfCancelled()) return false;
		if (!FHotUpdatePackageHelper::CompileProject(CurrentConfig.Platform))
		{
			CurrentResult = MakeErrorResult(TEXT("项目编译失败"));
			return false;
		}
	}
	else
	{
		UE_LOG(LogHotUpdateEditor, Log, TEXT("跳过编译步骤 (bSkipBuild = true)"));
	}

	// Cook 资源（增量模式延迟到差异计算和依赖收集之后）
	if (!CurrentConfig.bSkipCook)
	{
		if (CurrentConfig.bIncrementalCook)
		{
			UE_LOG(LogHotUpdateEditor, Log, TEXT("增量 Cook 模式: Cook 将在 Diff 之后执行"));
		}
		else
		{
			UpdateProgress(TEXT("Cook 资源"), TEXT(""), 0, 0);
			if (StopIfCancelled()) return false;
			if (!FHotUpdatePackageHelper::CookAllAssets(CurrentConfig.Platform, CurrentConfig.IoStoreConfig.bUseIoStore))
			{
				CurrentResult = MakeErrorResult(TEXT("Cook 资源失败"));
				return false;
			}
		}
	}
	else
	{
		UE_LOG(LogHotUpdateEditor, Log, TEXT("跳过 Cook 步骤 (bSkipCook = true)"));
	}

	return true;
}

bool FHotUpdatePatchPackageBuilder::ComputeChanges(FPatchBuildContext& Ctx)
{
	// 收集当前资源，使用 PrepareBuild 读取的基线
	UpdateProgress(TEXT("收集资源"), TEXT(""), 0, 0);
	FString ErrorMessage;
	if (CurrentConfig.bSynchronousMode && !CollectAssets(ErrorMessage))
	{
		CurrentResult = MakeErrorResult(ErrorMessage);
		return false;
	}

	// 收集源文件路径
	if (!CollectSourceFilePaths(Ctx.AssetSourcePaths, Ctx.NonAssetSourcePaths, ErrorMessage))
	{
		CurrentResult = MakeErrorResult(TEXT("没有可打包的资源文件"));
		return false;
	}

	// 构建绝对路径 -> 资产虚拟路径映射（用于 manifest 生成）
	for (const FString& AssetPath : CurrentConfig.AssetPaths)
	{
		const FString SourcePath = FHotUpdatePackageHelper::GetAssetSourcePath(AssetPath);
		if (!SourcePath.IsEmpty())
		{
			FString AbsPath = FPaths::ConvertRelativePathToFull(SourcePath);
			Ctx.AbsolutePathToAssetPath.Add(AbsPath, AssetPath);
		}
	}
	for (const FString& FilePath : CurrentConfig.NonAssetPaths)
	{
		FString AbsPath = FPaths::ConvertRelativePathToFull(FilePath);
		FString VirtualPath = FHotUpdatePackageHelper::FilePathToContentMountPath(FilePath);
		if (!VirtualPath.IsEmpty())
		{
			Ctx.AbsolutePathToAssetPath.Add(AbsPath, VirtualPath);
		}
	}

	// 3. 计算当前资源 Hash 和 Size（使用虚拟路径作为 key，与基础 manifest 一致）
	UpdateProgress(TEXT("计算资产 Hash"), TEXT(""), 0, Ctx.AssetSourcePaths.Num());
	for (int32 i = 0; i < Ctx.AssetSourcePaths.Num(); i++)
	{
		if (StopIfCancelled()) return false;

		const FString& SourcePath = Ctx.AssetSourcePaths[i];
		const FString* VirtualPath = Ctx.AbsolutePathToAssetPath.Find(SourcePath);
		FString Key = VirtualPath ? *VirtualPath : SourcePath;
		Ctx.CurrentAssetHashes.Add(Key, UHotUpdateFileUtils::CalculateFileHash(SourcePath));
		Ctx.CurrentAssetSizes.Add(Key, IFileManager::Get().FileSize(*SourcePath));
		UpdateProgress(TEXT("计算资产 Hash"), SourcePath, i + 1, Ctx.AssetSourcePaths.Num());
	}

	UpdateProgress(TEXT("计算非资产 Hash"), TEXT(""), 0, Ctx.NonAssetSourcePaths.Num());
	for (int32 i = 0; i < Ctx.NonAssetSourcePaths.Num(); i++)
	{
		if (StopIfCancelled()) return false;

		const FString& SourcePath = Ctx.NonAssetSourcePaths[i];
		const FString* VirtualPath = Ctx.AbsolutePathToAssetPath.Find(SourcePath);
		FString Key = VirtualPath ? *VirtualPath : SourcePath;
		Ctx.CurrentNonAssetHashes.Add(Key, UHotUpdateFileUtils::CalculateFileHash(SourcePath));
		Ctx.CurrentNonAssetSizes.Add(Key, IFileManager::Get().FileSize(*SourcePath));
		UpdateProgress(TEXT("计算非资产 Hash"), SourcePath, i + 1, Ctx.NonAssetSourcePaths.Num());
	}

	// 4. 计算差异（使用虚拟路径作为 key，与基础 manifest 一致）
	UpdateProgress(TEXT("计算差异"), TEXT(""), 0, 0);

	// 将绝对路径数组转换为虚拟路径数组
	TArray<FString> AssetVirtualPaths;
	for (const FString& AbsPath : Ctx.AssetSourcePaths)
	{
		const FString* VirtualPath = Ctx.AbsolutePathToAssetPath.Find(AbsPath);
		AssetVirtualPaths.Add(VirtualPath ? *VirtualPath : AbsPath);
	}
	TArray<FString> NonAssetVirtualPaths;
	for (const FString& AbsPath : Ctx.NonAssetSourcePaths)
	{
		const FString* VirtualPath = Ctx.AbsolutePathToAssetPath.Find(AbsPath);
		NonAssetVirtualPaths.Add(VirtualPath ? *VirtualPath : AbsPath);
	}

	TArray<FString> ChangedAssetPaths;
	TArray<FString> ChangedNonAssetPaths;
	FHotUpdateDiffReport AssetDiffReport;
	FHotUpdateDiffReport NonAssetDiffReport;

	if (!ComputeDiff(AssetVirtualPaths, Ctx.CurrentAssetHashes, Ctx.CurrentAssetSizes, Ctx.BaseManifestData.AssetHashes, Ctx.BaseManifestData.AssetSizes, ChangedAssetPaths, AssetDiffReport))
	{
		CurrentResult = MakeErrorResult(TEXT("计算资产差异失败"));
		return false;
	}

	if (!ComputeDiff(NonAssetVirtualPaths, Ctx.CurrentNonAssetHashes, Ctx.CurrentNonAssetSizes, Ctx.BaseManifestData.NonAssetHashes, Ctx.BaseManifestData.NonAssetSizes, ChangedNonAssetPaths, NonAssetDiffReport))
	{
		CurrentResult = MakeErrorResult(TEXT("计算非资产差异失败"));
		return false;
	}

	if (!ChangedAssetPaths.IsEmpty())
	{
		const FString PatchFormat = CurrentConfig.IoStoreConfig.bUseIoStore ? TEXT("iostore") : TEXT("pak");
		if (!Ctx.BaseManifestData.AssetFormat.IsEmpty() && Ctx.BaseManifestData.AssetFormat != PatchFormat)
		{
			CurrentResult = MakeErrorResult(FString::Printf(TEXT("补丁 UE 资产格式 (%s) 必须与基础版本 (%s) 一致"),
				*PatchFormat, *Ctx.BaseManifestData.AssetFormat));
			return false;
		}
		Ctx.BaseManifestData.AssetFormat = PatchFormat;
	}

	// 合并 DiffReport
	Ctx.DiffReport.BaseVersion = CurrentConfig.BaseVersion;
	Ctx.DiffReport.TargetVersion = CurrentConfig.PatchVersion;
	Ctx.DiffReport.AddedAssets = AssetDiffReport.AddedAssets;
	Ctx.DiffReport.AddedAssets.Append(NonAssetDiffReport.AddedAssets);
	Ctx.DiffReport.ModifiedAssets = AssetDiffReport.ModifiedAssets;
	Ctx.DiffReport.ModifiedAssets.Append(NonAssetDiffReport.ModifiedAssets);
	Ctx.DiffReport.DeletedAssets = AssetDiffReport.DeletedAssets;
	Ctx.DiffReport.DeletedAssets.Append(NonAssetDiffReport.DeletedAssets);
	Ctx.DiffReport.UnchangedAssets = AssetDiffReport.UnchangedAssets;
	Ctx.DiffReport.UnchangedAssets.Append(NonAssetDiffReport.UnchangedAssets);

	UE_LOG(LogHotUpdateEditor, Display, TEXT("差异: 资产(新增 %d, 修改 %d), 非资产(新增 %d, 修改 %d)"),
		AssetDiffReport.AddedAssets.Num(), AssetDiffReport.ModifiedAssets.Num(),
		NonAssetDiffReport.AddedAssets.Num(), NonAssetDiffReport.ModifiedAssets.Num());

	// 这里只确定增量 Cook 根包，不在工作线程查询 AssetRegistry。
	if (StopIfCancelled()) return false;
	if (CurrentConfig.bIncrementalCook && !CurrentConfig.bSkipCook && !ChangedAssetPaths.IsEmpty())
	{
		// 提取修改资源（有 Cooked 输出，Hash 变了）
		TArray<FString>& AssetsToCook = Ctx.IncrementalCookPackages;
		TSet<FString> AddedAssetsSet;
		UE_LOG(LogHotUpdateEditor, Display, TEXT("增量 Cook: ModifiedAssets.Num=%d"), Ctx.DiffReport.ModifiedAssets.Num());
		for (const FHotUpdateAssetDiff& Diff : Ctx.DiffReport.ModifiedAssets)
		{
			if (FHotUpdatePackageHelper::IsValidPackagePath(Diff.AssetPath))
			{
				FString PackageName = FHotUpdatePackageHelper::FilePathToLongPackageName(Diff.AssetPath);
				if (!PackageName.IsEmpty())
				{
					if (!AddedAssetsSet.Contains(PackageName))
					{
						AssetsToCook.Add(PackageName);
						AddedAssetsSet.Add(PackageName);
						UE_LOG(LogHotUpdateEditor, Display, TEXT("增量 Cook: 添加修改资产: %s -> %s"), *Diff.AssetPath, *PackageName);
					}
				}
			}
			else
			{
				UE_LOG(LogHotUpdateEditor, Display, TEXT("增量 Cook: 跳过非资产文件: %s"), *Diff.AssetPath);
			}
		}

		// 不在基础 FileManifest 中的资源 = 新增资源
		const TArray<FString>& AllPackagingAssetPaths = CurrentConfig.AssetPaths;

		TSet<FString> BaseAssetSet;
		for (const auto& Pair : Ctx.BaseManifestData.AssetHashes)
		{
			BaseAssetSet.Add(Pair.Key);
		}

		for (const FString& AssetPath : AllPackagingAssetPaths)
		{
			if (FHotUpdatePackageHelper::IsExternalAsset(AssetPath))
			{
				continue;
			}

			FString AssetSourcePath = FHotUpdatePackageHelper::GetAssetSourcePath(AssetPath);
			if (AssetSourcePath.IsEmpty())
			{
				AssetsToCook.Add(AssetPath);
				UE_LOG(LogHotUpdateEditor, Warning, TEXT("增量 Cook: 无法获取源路径，视为新增: %s"), *AssetPath);
				continue;
			}

			if (!BaseAssetSet.Contains(AssetPath))
			{
				if (!AddedAssetsSet.Contains(AssetPath))
				{
					AssetsToCook.Add(AssetPath);
					AddedAssetsSet.Add(AssetPath);
					UE_LOG(LogHotUpdateEditor, Display, TEXT("增量 Cook: 发现新增资源: %s"), *AssetPath);
				}
			}
		}

		UE_LOG(LogHotUpdateEditor, Display, TEXT("增量 Cook: 需要 Cook %d 个资源 (修改 %d + 新增)"), AssetsToCook.Num(), Ctx.DiffReport.ModifiedAssets.Num());

		if (AssetsToCook.IsEmpty())
		{
			UE_LOG(LogHotUpdateEditor, Log, TEXT("增量 Cook: 没有需要 Cook 的资源变更"));
		}
	}

	UE_LOG(LogHotUpdateEditor, Log, TEXT("增量模式: 变更资源 (新增 %d + 修改 %d)"), Ctx.DiffReport.AddedAssets.Num(), Ctx.DiffReport.ModifiedAssets.Num());

	// 检查是否有变更
	UE_LOG(LogHotUpdateEditor, Display, TEXT("ChangedAssetPaths.Num=%d, ChangedNonAssetPaths.Num=%d"), ChangedAssetPaths.Num(), ChangedNonAssetPaths.Num());

	Ctx.ChangedAssetPaths = MoveTemp(ChangedAssetPaths);
	Ctx.ChangedNonAssetPaths = MoveTemp(ChangedNonAssetPaths);

	if ((Ctx.ChangedAssetPaths.Num() + Ctx.ChangedNonAssetPaths.Num()) == 0)
	{
		CurrentResult.bSuccess = true;
		CurrentResult.bNoChanges = true;
		CurrentResult.ErrorMessage = TEXT("没有发现资源变更");
		CurrentResult.DiffReport = Ctx.DiffReport;
		return false;
	}

	return true;
}

bool FHotUpdatePatchPackageBuilder::CreatePatchContainer(FPatchBuildContext& Ctx)
{
	// 确定输出目录
	Ctx.OutputDir = CurrentConfig.OutputDirectory.Path;
	if (Ctx.OutputDir.IsEmpty())
	{
		Ctx.OutputDir = HotUpdateUtils::GetVersionsRootDir();
	}

	FString PlatformStr = HotUpdateUtils::GetPlatformString(CurrentConfig.Platform);
	Ctx.OutputDir = FPaths::Combine(Ctx.OutputDir, CurrentConfig.PatchVersion, PlatformStr);
	FPaths::NormalizeDirectoryName(Ctx.OutputDir);

	FString Conflict;
	if (!FHotUpdateVersionManager::CheckNewTarget(CurrentConfig.PatchVersion, CurrentConfig.Platform, { Ctx.OutputDir }, Conflict))
	{
		CurrentResult = MakeErrorResult(Conflict);
		return false;
	}
	IPlatformFile::GetPlatformPhysical().CreateDirectoryTree(*Ctx.OutputDir);

	// 创建 Patch IoStore 容器
	UpdateProgress(TEXT("创建 Patch 容器"), TEXT(""), 0, (Ctx.ChangedAssetPaths.Num() + Ctx.ChangedNonAssetPaths.Num()));
	if (StopIfCancelled()) return false;

	if ((Ctx.ChangedAssetPaths.Num() + Ctx.ChangedNonAssetPaths.Num()) > 0)
	{
		FHotUpdateIoStoreBuilder IoStoreBuilder;

		FHotUpdateIoStoreConfig IoStoreConfig = CurrentConfig.IoStoreConfig;
		IoStoreConfig.ContainerName = FString::Printf(TEXT("Patch_%s_P"), *CurrentConfig.PatchVersion);

		FString PaksDir = FPaths::Combine(Ctx.OutputDir, TEXT("Paks"));
		IPlatformFile::GetPlatformPhysical().CreateDirectoryTree(*PaksDir);

		FString PatchOutputPath = FPaths::Combine(PaksDir, IoStoreConfig.ContainerName);

		TArray<FString> VirtualPackagePaths;
		VirtualPackagePaths.Reserve(Ctx.ChangedAssetPaths.Num() + Ctx.ChangedNonAssetPaths.Num());

		// ChangedAssetPaths 已经是虚拟路径（/Game/...），直接使用
		VirtualPackagePaths.Append(Ctx.ChangedAssetPaths);
		VirtualPackagePaths.Append(Ctx.ChangedNonAssetPaths);

		FString CookedPlatformDir = FHotUpdatePackageHelper::GetPatchCookedPlatformDir(CurrentConfig.Platform, IoStoreConfig.bUseIoStore);
		FHotUpdateIoStoreResult IoStoreResult = IoStoreBuilder.BuildIoStoreContainer(VirtualPackagePaths, PatchOutputPath, IoStoreConfig, CookedPlatformDir);

		if (!IoStoreResult.bSuccess)
		{
			CurrentResult = MakeErrorResult(FString::Printf(TEXT("Patch 容器创建失败: %s"), *IoStoreResult.ErrorMessage));
			return false;
		}

		Ctx.PatchUtocPath = IoStoreResult.UtocPath;
		Ctx.PatchUcasPath = IoStoreResult.UcasPath;
		Ctx.PatchSize = IoStoreResult.ContainerSize;

		UE_LOG(LogHotUpdateEditor, Log, TEXT("Patch 容器创建成功: %s, 大小 %lld 字节"), *Ctx.PatchUtocPath, Ctx.PatchSize);
	}

	return true;
}

bool FHotUpdatePatchPackageBuilder::BuildAndRegisterManifest(FPatchBuildContext& Ctx, FHotUpdatePatchPackageResult& Result)
{
	// 链式补丁继续引用基准版本记录的容器及其全部文件。
	const FHotUpdateManifest& BaseManifest = *Ctx.BaseManifest;
	for (const FHotUpdateContainerInfo& Container : BaseManifest.Containers)
	{
		if (Container.ContainerType != EHotUpdateContainerType::Patch)
		{
			continue;
		}
		if (Container.OriginVersion.IsEmpty() || Container.PakFile.Path.IsEmpty()
			|| (!Container.UtocFile.Path.IsEmpty() && Container.UcasFile.Path.IsEmpty()))
		{
			CurrentResult = MakeErrorResult(FString::Printf(TEXT("基准版本的容器清单不完整，请重新构建该版本: %s"), *Container.ContainerName));
			return false;
		}
		Ctx.BaseContainers.Add(Container);
	}

	// 生成 Manifest
	UpdateProgress(TEXT("生成 Manifest"), TEXT(""), 0, 0);

	// 运行时 manifest 记录原始首包版本：基础包取自身版本，热更包继承基准清单记录的原始首包
	if (BaseManifest.PackageKind == EHotUpdatePackageKind::Base)
	{
		if (!BaseManifest.BaseVersion.IsEmpty() && BaseManifest.BaseVersion != BaseManifest.VersionInfo.ToString())
		{
			CurrentResult = MakeErrorResult(TEXT("基准清单记录的基础版本与自身版本不一致，请重新构建基准版本"));
			return false;
		}
		CurrentConfig.BaseVersion = BaseManifest.VersionInfo.ToString();
	}
	else
	{
		CurrentConfig.BaseVersion = BaseManifest.BaseVersion;
	}
	if (!FHotUpdateVersionInfo::FromString(CurrentConfig.BaseVersion).bIsValid)
	{
		CurrentResult = MakeErrorResult(TEXT("基准清单缺少原始首包关联，请重新构建首包"));
		return false;
	}

	FString ManifestPath = FPaths::Combine(Ctx.OutputDir, TEXT("manifest.json"));

	if (!GenerateManifest(ManifestPath, Ctx.PatchUtocPath, Ctx.PatchUcasPath, Ctx.DiffReport,
		Ctx.BaseManifestData.AssetFormat, Ctx.BaseContainers))
	{
		CurrentResult = MakeErrorResult(TEXT("生成 Manifest 失败"));
		return false;
	}

	// 注册版本
	UpdateProgress(TEXT("注册版本"), TEXT(""), 0, 0);

	FHotUpdateVersionManager VersionManager;

	FHotUpdateEditorVersionInfo VersionInfo;
	VersionInfo.VersionString = CurrentConfig.PatchVersion;
	VersionInfo.PackageKind = EHotUpdatePackageKind::Patch;
	// The editor registry retains the immediate build dependency for deletion protection.
	// Runtime manifests above associate every patch with the original program base.
	VersionInfo.BaseVersion = Ctx.ActualBaseVersion;
	VersionInfo.Platform = CurrentConfig.Platform;
	VersionInfo.CreatedTime = FDateTime::Now();
	VersionInfo.FileManifestPath = FPaths::Combine(Ctx.OutputDir, TEXT("filemanifest.json"));
	VersionInfo.UtocPath = Ctx.PatchUtocPath;
	VersionInfo.AssetCount = Ctx.DiffReport.AddedAssets.Num() + Ctx.DiffReport.ModifiedAssets.Num() + Ctx.DiffReport.UnchangedAssets.Num();
	VersionInfo.PackageSize = Ctx.PatchSize;

	if (!VersionManager.RegisterVersion(VersionInfo))
	{
		CurrentResult = MakeErrorResult(TEXT("补丁版本注册失败，请核对版本冲突和本机注册表后再构建。"));
		return false;
	}

	// 填充结果
	Result.bSuccess = true;
	Result.OutputDirectory = Ctx.OutputDir;
	Result.PatchVersion = CurrentConfig.PatchVersion;
	Result.BaseVersion = Ctx.ActualBaseVersion;
	Result.DiffReport = Ctx.DiffReport;
	Result.ChangedAssetCount = (Ctx.ChangedAssetPaths.Num() + Ctx.ChangedNonAssetPaths.Num());
	Result.PatchUtocPath = Ctx.PatchUtocPath;
	Result.PatchUcasPath = Ctx.PatchUcasPath;
	Result.PatchSize = Ctx.PatchSize;
	Result.ManifestFilePath = ManifestPath;

	UE_LOG(LogHotUpdateEditor, Log, TEXT("更新包构建成功: %s, 变更 %d 个资源, 大小 %lld 字节"), *Ctx.OutputDir, Result.ChangedAssetCount, Ctx.PatchSize);

	return true;
}

// === 阶段子函数实现 ===

bool FHotUpdatePatchPackageBuilder::CollectSourceFilePaths(
	TArray<FString>& OutAssetSourcePaths,
	TArray<FString>& OutNonAssetSourcePaths,
	FString& OutErrorMessage)
{
	// 收集 UE 资产源文件路径
	for (const FString& AssetPath : CurrentConfig.AssetPaths)
	{
		const FString SourcePath = FHotUpdatePackageHelper::GetAssetSourcePath(AssetPath);
		if (!SourcePath.IsEmpty() && FPaths::FileExists(*SourcePath))
		{
			OutAssetSourcePaths.Add(FPaths::ConvertRelativePathToFull(SourcePath));
		}
		else
		{
			UE_LOG(LogHotUpdateEditor, Verbose, TEXT("跳过源文件不存在的资产: %s -> %s"), *AssetPath, *SourcePath);
		}
	}

	// 收集非资产源文件路径
	for (const FString& FilePath : CurrentConfig.NonAssetPaths)
	{
		if (FPaths::FileExists(*FilePath))
		{
			OutNonAssetSourcePaths.Add(FPaths::ConvertRelativePathToFull(FilePath));
		}
		else
		{
			UE_LOG(LogHotUpdateEditor, Verbose, TEXT("跳过源文件不存在的非资产文件: %s"), *FilePath);
		}
	}

	return OutAssetSourcePaths.Num() > 0 || OutNonAssetSourcePaths.Num() > 0;
}

void FHotUpdatePatchPackageBuilder::FlushProgress()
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
