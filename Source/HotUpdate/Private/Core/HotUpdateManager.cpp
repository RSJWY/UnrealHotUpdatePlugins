// Copyright czm. All Rights Reserved.

#include "Core/HotUpdateManager.h"
#include "HotUpdate.h"
#include "Core/HotUpdateSettings.h"
#include "Core/HotUpdateFileUtils.h"
#include "Core/HotUpdateUrl.h"
#include "Core/HotUpdateVersionStorage.h"
#include "Download/HotUpdateDownloaderBase.h"
#include "HotUpdatePakManager.h"
#include "HttpModule.h"
#include "Interfaces/IHttpRequest.h"
#include "Interfaces/IHttpResponse.h"
#include "Dom/JsonObject.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Misc/Paths.h"
#include "Misc/FileHelper.h"
#include "HAL/PlatformFileManager.h"
#include "HAL/FileManager.h"
#include "Async/Async.h"
#include <atomic>

namespace
{
	/// 启动自动检查的延迟秒数（留出首帧地图与 Widget 初始化时间）
	constexpr float AutoCheckDelaySeconds = 1.0f;

	FString GetVersionRequestError(const FHttpRequestPtr& Request, const FHttpResponsePtr& Response, bool bRequestSucceeded)
	{
		if (!bRequestSucceeded || !Response.IsValid())
		{
			return Request.IsValid()
				? FString::Printf(TEXT("网络请求失败 (%s)"), LexToString(Request->GetFailureReason()))
				: TEXT("网络请求失败");
		}

		const int32 Status = Response->GetResponseCode();
		return EHttpResponseCodes::IsOk(Status) ? FString() : FString::Printf(TEXT("服务器返回 HTTP %d"), Status);
	}

	struct FLocalCopyTask
	{
		FString SourcePath;
		FString DestPath;
		FString TempPath;
		int64 ExpectedSize = 0;
		FString ExpectedHash;
	};

	FString NormalizeLocalPath(const FString& Path)
	{
		FString Result = FPaths::ConvertRelativePathToFull(Path);
		FPaths::NormalizeDirectoryName(Result);
		return Result;
	}

	bool AreAdditionalFilesEquivalent(const TArray<FHotUpdateFileInfo>& Left, const TArray<FHotUpdateFileInfo>& Right)
	{
		if (Left.Num() != Right.Num())
		{
			return false;
		}

		auto Less = [](const FHotUpdateFileInfo& A, const FHotUpdateFileInfo& B)
		{
			if (A.Path != B.Path)
			{
				return A.Path < B.Path;
			}
			if (A.Size != B.Size)
			{
				return A.Size < B.Size;
			}
			return A.Hash < B.Hash;
		};
		TArray<FHotUpdateFileInfo> SortedLeft = Left;
		TArray<FHotUpdateFileInfo> SortedRight = Right;
		SortedLeft.Sort(Less);
		SortedRight.Sort(Less);
		for (int32 Index = 0; Index < SortedLeft.Num(); ++Index)
		{
			if (!(SortedLeft[Index] == SortedRight[Index]))
			{
				return false;
			}
		}
		return true;
	}

	bool IsSafeRelativeFilePath(const FString& Path)
	{
		if (Path.IsEmpty() || Path.Contains(TEXT(":")) || Path.StartsWith(TEXT("/")) || Path.StartsWith(TEXT("\\")))
		{
			return false;
		}
		FString Normalized = Path;
		Normalized.ReplaceInline(TEXT("\\"), TEXT("/"));
		TArray<FString> Parts;
		Normalized.ParseIntoArray(Parts, TEXT("/"));
		for (const FString& Part : Parts)
		{
			if (Part == TEXT(".."))
			{
				return false;
			}
		}
		return Parts.Num() > 0;
	}
}

UHotUpdateManager::UHotUpdateManager()
	: CurrentState(EHotUpdateState::Idle)
	, ActiveUpdateMode(EHotUpdateMode::Online)
	, bInitialized(false)
{
}

void UHotUpdateManager::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);

	if (bInitialized)
	{
		UE_LOG(LogHotUpdate, Warning, TEXT("HotUpdateManager::Initialize called more than once, ignoring"));
		return;
	}

	// 按依赖顺序初始化：配置 -> 存储与 Pak 管理 -> 下载器 -> 恢复历史补丁挂载 -> 调度自动检查
	if (!InitializeSettings())
	{
		return;
	}
	const UHotUpdateSettings* Settings = UHotUpdateSettings::Get();

	InitializeStorage(*Settings);
	InitializeDownloader(*Settings);
	RestoreLocalPackages();
	ScheduleAutoCheck();

	bInitialized = true;
	UE_LOG(LogHotUpdate, Log, TEXT("HotUpdateManager initialized (mode=%s, local pak dir=%s)"),
		ActiveUpdateMode == EHotUpdateMode::Local ? TEXT("Local") : TEXT("Online"),
		*Settings->GetLocalPakFullPath());
}

void UHotUpdateManager::Deinitialize()
{
	UE_LOG(LogHotUpdate, Log, TEXT("HotUpdateManager deinitializing"));

	// 先禁止新请求并停止所有后台工作，再按依赖反序释放子对象
	bInitialized = false;
	StopActiveWork();

	if (Downloader)
	{
		Downloader->OnProgress.RemoveDynamic(this, &UHotUpdateManager::HandleDownloadProgress);
		Downloader->OnComplete.RemoveDynamic(this, &UHotUpdateManager::HandleDownloadComplete);
		Downloader->CancelDownload(false);
		Downloader = nullptr;
	}

	PakManager.Reset();
	VersionStorage.Reset();
	CurrentState = EHotUpdateState::Idle;

	Super::Deinitialize();
	UE_LOG(LogHotUpdate, Log, TEXT("HotUpdateManager deinitialized"));
}

bool UHotUpdateManager::InitializeSettings()
{
	UHotUpdateSettings* Settings = UHotUpdateSettings::Get();
	if (!Settings)
	{
		UE_LOG(LogHotUpdate, Error, TEXT("HotUpdateManager: UHotUpdateSettings not found, plugin will not function"));
		return false;
	}

	// 每次 GameInstance 初始化都重读一次 ini，确保编辑器 PIE 重启后修改配置能生效
	Settings->Reload();
	ActiveUpdateMode = Settings->UpdateMode;
	return true;
}

void UHotUpdateManager::InitializeStorage(const UHotUpdateSettings& Settings)
{
	VersionStorage = MakeUnique<FHotUpdateVersionStorage>();
	VersionStorage->Initialize(Settings.GetLocalPakFullPath());

	CurrentVersion = FHotUpdateVersionInfo();
	VersionStorage->LoadLocalVersion(CurrentVersion);

	PakManager = MakeUnique<FHotUpdatePakManager>();
	PakManager->Initialize(Settings.GetLocalPakFullPath());
}

void UHotUpdateManager::InitializeDownloader(const UHotUpdateSettings& Settings)
{
	Downloader = UHotUpdateDownloaderBase::CreateDownloader(this);
	if (!Downloader)
	{
		UE_LOG(LogHotUpdate, Error, TEXT("HotUpdateManager: failed to create downloader"));
		return;
	}

	Downloader->Initialize(Settings.MaxConcurrentDownloads);
	Downloader->OnProgress.AddDynamic(this, &UHotUpdateManager::HandleDownloadProgress);
	Downloader->OnComplete.AddDynamic(this, &UHotUpdateManager::HandleDownloadComplete);
}

void UHotUpdateManager::RestoreLocalPackages()
{
	// 重启后先恢复挂载上次成功安装的补丁（读取本地缓存 manifest），版本检查在其后异步进行
	if (!VersionStorage || !PakManager)
	{
		return;
	}

	FHotUpdateManifest LocalManifest;
	if (VersionStorage->LoadLocalManifest(LocalManifest) && LocalManifest.Containers.Num() > 0)
	{
		const int32 MountedCount = PakManager->MountManifestPaks(LocalManifest, CurrentVersion);
		UE_LOG(LogHotUpdate, Log, TEXT("Restored local paks: %d/%d containers mounted (version %s)"),
			MountedCount, LocalManifest.Containers.Num(), *LocalManifest.VersionInfo.ToString());
		if (MountedCount < LocalManifest.Containers.Num())
		{
			UE_LOG(LogHotUpdate, Warning, TEXT("Local pak restore incomplete (%d/%d); check local storage files or re-run update"),
				MountedCount, LocalManifest.Containers.Num());
		}
	}
}

void UHotUpdateManager::ScheduleAutoCheck()
{
	const UHotUpdateSettings* Settings = UHotUpdateSettings::Get();
	if (!Settings || !Settings->bAutoCheckOnStartup)
	{
		return;
	}

	CancelAutoCheck();

	// 使用跨地图 Ticker，避免启动地图加载后初始 Untitled 世界销毁导致定时器丢失
	TWeakObjectPtr<UHotUpdateManager> WeakThis(this);
	AutoCheckTickerHandle = FTSTicker::GetCoreTicker().AddTicker(
		TEXT("HotUpdate.AutoCheck"), AutoCheckDelaySeconds,
		[WeakThis](float) -> bool
		{
			if (UHotUpdateManager* Self = WeakThis.Get())
			{
				Self->AutoCheckTickerHandle.Reset();
				if (Self->bInitialized)
				{
					Self->CheckForUpdate();
				}
			}
			return false;
		});
}

void UHotUpdateManager::CancelAutoCheck()
{
	if (AutoCheckTickerHandle.IsValid())
	{
		FTSTicker::RemoveTicker(AutoCheckTickerHandle);
		AutoCheckTickerHandle.Reset();
	}
}

void UHotUpdateManager::StopActiveWork()
{
	CancelAutoCheck();

	if (LocalCopyCancelFlag.IsValid())
	{
		LocalCopyCancelFlag->store(true);
		LocalCopyCancelFlag.Reset();
	}

	// 先取消 Flow，阻断后续步骤继续触发下载或安装
	if (FlowContext.Flow.IsValid() && FlowContext.Flow->IsRunning())
	{
		FlowContext.Flow->CancelFlow();
	}
	FlowContext.Reset();
}

void UHotUpdateManager::CheckForUpdate()
{
	if (!bInitialized)
	{
		UE_LOG(LogHotUpdate, Warning, TEXT("CheckForUpdate ignored: HotUpdateManager is not initialized"));
		return;
	}

	// 手动触发检查时取消尚未触发的启动自动检查，避免短时间重复发起两次检查
	CancelAutoCheck();

	const UHotUpdateSettings* Settings = UHotUpdateSettings::Get();
	if (!Settings)
	{
		UE_LOG(LogHotUpdate, Error, TEXT("CheckForUpdate: Settings not available"));
		return;
	}
	if (ActiveUpdateMode == EHotUpdateMode::Local)
	{
		UE_LOG(LogHotUpdate, Log, TEXT("CheckForUpdate (Local): LocalSource = [%s]"), *Settings->GetLocalSourceFullPath());
	}
	else
	{
		UE_LOG(LogHotUpdate, Log, TEXT("CheckForUpdate (Online): ManifestUrl = [%s]"), *Settings->ManifestUrl);
	}

	StartFlow();
}

void UHotUpdateManager::SetUpdateMode(EHotUpdateMode NewMode)
{
	if (CurrentState == EHotUpdateState::CheckingVersion
		|| CurrentState == EHotUpdateState::Downloading
		|| CurrentState == EHotUpdateState::Installing)
	{
		UE_LOG(LogHotUpdate, Warning, TEXT("Cannot change update mode while hot update is in progress (state %d)"), (int32)CurrentState);
		return;
	}

	ActiveUpdateMode = NewMode;
	UE_LOG(LogHotUpdate, Log, TEXT("Update mode changed to %s"), NewMode == EHotUpdateMode::Local ? TEXT("Local") : TEXT("Online"));
}

bool UHotUpdateManager::StartDownload()
{
	if (CurrentState != EHotUpdateState::UpdateAvailable && CurrentState != EHotUpdateState::Downloaded)
	{
		UE_LOG(LogHotUpdate, Warning, TEXT("Cannot start download in current state: %d"), (int32)CurrentState);
		return false;
	}

	if (VersionCheckResult.UpdateContainers.Num() == 0)
	{
		// 版本号有更新但容器无变化（例如仅清单变化）：无需下载，直接进入安装阶段
		UE_LOG(LogHotUpdate, Log, TEXT("No changed containers, skipping straight to install"));
		HandleDownloadComplete(true, TEXT(""));
		return true;
	}

	if (ActiveUpdateMode == EHotUpdateMode::Local)
	{
		return StartLocalCopy();
	}

	if (!Downloader)
	{
		UE_LOG(LogHotUpdate, Error, TEXT("Downloader not initialized"));
		FailDownload(EHotUpdateError::DownloadFailed, TEXT("下载服务未初始化"));
		return false;
	}

	const UHotUpdateSettings* Settings = UHotUpdateSettings::Get();
	const FString ManifestDirectory = HotUpdateUrl::GetDirectory(FlowContext.ManifestUrl);
	if (Settings->ResourceBaseUrl.IsEmpty() && ManifestDirectory.IsEmpty())
	{
		FailDownload(EHotUpdateError::InvalidUrl, TEXT("无法从清单地址确定补丁下载目录"));
		return false;
	}

	SetState(EHotUpdateState::Downloading);
	const FString ManifestVersion = LatestVersion.ToString();
	const FString SaveDir = Settings->GetLocalPakFullPath() / ManifestVersion;
	if (Settings->ResourceBaseUrl.IsEmpty())
	{
		Downloader->AddManifestDownloadTasks(VersionCheckResult.UpdateContainers, ManifestDirectory, ManifestVersion, SaveDir);
	}
	else
	{
		Downloader->AddContainerDownloadTasks(VersionCheckResult.UpdateContainers, Settings->ResourceBaseUrl, SaveDir);
	}
	Downloader->StartDownload();

	UE_LOG(LogHotUpdate, Log, TEXT("Starting container download for version %s, %d containers"),
		*LatestVersion.ToString(), VersionCheckResult.UpdateContainers.Num());
	return true;
}

void UHotUpdateManager::PauseDownload()
{
	if (ActiveUpdateMode == EHotUpdateMode::Local)
	{
		UE_LOG(LogHotUpdate, Warning, TEXT("PauseDownload is not supported for local file copy"));
		return;
	}
	if (Downloader && CurrentState == EHotUpdateState::Downloading)
	{
		Downloader->PauseDownload();
		SetState(EHotUpdateState::Paused);
		UE_LOG(LogHotUpdate, Log, TEXT("Download paused"));
	}
}

void UHotUpdateManager::ResumeDownload()
{
	if (Downloader && CurrentState == EHotUpdateState::Paused)
	{
		Downloader->ResumeDownload();
		SetState(EHotUpdateState::Downloading);
		UE_LOG(LogHotUpdate, Log, TEXT("Download resumed"));
	}
}

void UHotUpdateManager::CancelDownload()
{
	if (LocalCopyCancelFlag.IsValid())
	{
		LocalCopyCancelFlag->store(true);
		LocalCopyCancelFlag.Reset();
	}

	if (Downloader)
	{
		Downloader->CancelDownload();
	}
	SetState(EHotUpdateState::Idle);
	UE_LOG(LogHotUpdate, Log, TEXT("Download cancelled"));

	// 取消 Flow
	if (FlowContext.Flow.IsValid() && FlowContext.Flow->IsRunning())
	{
		FlowContext.Flow->CancelFlow();
	}
}

bool UHotUpdateManager::ApplyUpdate()
{
	if (CurrentState != EHotUpdateState::Downloaded)
	{
		UE_LOG(LogHotUpdate, Warning, TEXT("ApplyUpdate: Invalid state %d, only Downloaded is allowed"), (int32)CurrentState);
		return false;
	}

	SetState(EHotUpdateState::Installing);

	// 验证已下载文件的完整性
	FString FailureReason;
	bool bSuccess = VerifyDownloadedFiles(FailureReason);
	const EHotUpdateError FailureType = bSuccess ? EHotUpdateError::InstallFailed : EHotUpdateError::VerificationFailed;

	// 按 Manifest 中的容器列表挂载
	if (bSuccess && PakManager)
	{
		const int32 MountedCount = PakManager->MountManifestPaks(CachedServerManifest, LatestVersion);
		if (MountedCount != CachedServerManifest.Containers.Num())
		{
			bSuccess = false;
			FailureReason = FString::Printf(TEXT("Pak/IoStore 挂载不完整，已挂载 %d / %d 个补丁包。"),
				MountedCount, CachedServerManifest.Containers.Num());
			UE_LOG(LogHotUpdate, Error, TEXT("Failed to mount all manifest containers"));
		}
	}

	if (bSuccess)
	{
		// 更新本地版本、保存 Manifest、清理旧版本
		if (VersionStorage)
		{
			bSuccess = VersionStorage->SaveLocalVersion(LatestVersion);
			// 保存完整的服务器 Manifest 到本地缓存（用于下次增量下载对比）
			bSuccess = VersionStorage->SaveLocalManifest(CachedServerManifest) && bSuccess;
		}

		if (bSuccess)
		{
			CurrentVersion = LatestVersion;
			// 清理旧版本
			CleanupOldVersions();

			SetState(EHotUpdateState::Success);
			UE_LOG(LogHotUpdate, Log, TEXT("Update applied successfully (%s mode)"),
				ActiveUpdateMode == EHotUpdateMode::Local ? TEXT("Local") : TEXT("Online"));
		}
		else
		{
			FailureReason = TEXT("保存本地版本或清单文件失败");
		}
	}

	if (!bSuccess)
	{
		VersionCheckResult.ErrorCode = FailureType;
		VersionCheckResult.ErrorMessage = FailureReason;
		SetState(EHotUpdateState::Failed);
		UE_LOG(LogHotUpdate, Error, TEXT("ApplyUpdate failed: %s"), *FailureReason);
	}

	OnApplyComplete.Broadcast(bSuccess, bSuccess ? TEXT("") : FailureReason);
	return bSuccess;
}

void UHotUpdateManager::CleanupOldVersions() const
{
	const UHotUpdateSettings* Settings = UHotUpdateSettings::Get();
	if (!Settings || !Settings->bAutoCleanupOldVersions)
	{
		return;
	}

	// 从 manifest containers 中收集所有需要保留的版本号
	TSet<FString> ManifestVersions;
	for (const FHotUpdateContainerInfo& Container : CachedServerManifest.Containers)
	{
		if (!Container.Version.IsEmpty())
		{
			ManifestVersions.Add(Container.Version);
		}
	}

	if (ManifestVersions.Num() == 0)
	{
		UE_LOG(LogHotUpdate, Warning, TEXT("CleanupOldVersions: manifest has no container versions, skipping"));
		return;
	}

	const FString PakRootDir = Settings->GetLocalPakFullPath();
	IPlatformFile& PlatformFile = FPlatformFileManager::Get().GetPlatformFile();

	if (!PlatformFile.DirectoryExists(*PakRootDir))
	{
		return;
	}

	// 遍历本地版本目录，删除不在 manifest 中的版本
	int32 DeletedCount = 0;
	PlatformFile.IterateDirectory(*PakRootDir, [&](const TCHAR* Path, bool bIsDirectory)
	{
		if (!bIsDirectory)
		{
			return true;
		}

		FString DirName = FPaths::GetCleanFilename(Path);

		// 跳过非版本目录（如 VersionRegistry.json 所在的目录）
		if (!DirName.IsNumeric() && !DirName.Contains(TEXT(".")))
		{
			return true;
		}

		// 该版本在 manifest 中，保留
		if (ManifestVersions.Contains(DirName))
		{
			return true;
		}

		FString FullPath = FString(Path);
		if (PlatformFile.DeleteDirectoryRecursively(*FullPath))
		{
			DeletedCount++;
			UE_LOG(LogHotUpdate, Log, TEXT("Cleaned up old version not in manifest: %s"), *DirName);
		}

		return true;
	});

	if (DeletedCount > 0)
	{
		UE_LOG(LogHotUpdate, Log, TEXT("Cleanup complete: removed %d old versions, keeping versions: %s"),
			DeletedCount, *FString::Join(ManifestVersions.Array(), TEXT(", ")));
	}
}

void UHotUpdateManager::SetState(EHotUpdateState NewState)
{
	if (CurrentState != NewState)
	{
		EHotUpdateState OldState = CurrentState;
		CurrentState = NewState;
		UE_LOG(LogHotUpdate, Log, TEXT("State changed: %d -> %d"), (int32)OldState, (int32)NewState);
		OnStateChanged.Broadcast(NewState);
	}
}

bool UHotUpdateManager::VerifyDownloadedFiles(FString& OutFailureReason)
{
	const UHotUpdateSettings* Settings = UHotUpdateSettings::Get();
	FString BaseSaveDir = Settings->GetLocalPakFullPath();
	IPlatformFile& PlatformFile = FPlatformFileManager::Get().GetPlatformFile();

	int32 VerifiedCount = 0;
	int32 FailedCount = 0;

	// 验证单个文件
	auto VerifyFile = [&](const FString& FilePath, int64 ExpectedSize, const FString& ExpectedHash) -> bool
	{
		if (!PlatformFile.FileExists(*FilePath))
		{
			UE_LOG(LogHotUpdate, Error, TEXT("File missing: %s"), *FilePath);
			if (FailedCount == 0)
			{
				OutFailureReason = FString::Printf(TEXT("缺少补丁文件：%s"), *FilePath);
			}
			return false;
		}

		if (ExpectedSize > 0)
		{
			int64 ActualSize = IFileManager::Get().FileSize(*FilePath);
			if (ActualSize != ExpectedSize)
			{
				UE_LOG(LogHotUpdate, Error, TEXT("File size mismatch: %s (expected: %lld, actual: %lld)"),
					*FilePath, ExpectedSize, ActualSize);
				if (FailedCount == 0)
				{
					OutFailureReason = FString::Printf(TEXT("文件大小不符（预期 %lld 字节，实际 %lld 字节）：%s"),
						ExpectedSize, ActualSize, *FilePath);
				}
				return false;
			}
		}

		if (!ExpectedHash.IsEmpty())
		{
			FString ActualHash = UHotUpdateFileUtils::CalculateFileHash(FilePath);
			if (ActualHash != ExpectedHash)
			{
				UE_LOG(LogHotUpdate, Error, TEXT("File hash mismatch: %s (expected: %s, actual: %s)"),
					*FilePath, *ExpectedHash, *ActualHash);
				if (FailedCount == 0)
				{
					OutFailureReason = FString::Printf(TEXT("文件哈希不匹配：%s"), *FilePath);
				}
				return false;
			}
		}

		return true;
	};

	// 与 MountManifestPaks 保持一致：校验服务端清单中的全部容器（含本次跳过下载的未变更容器），
	// 避免容器哈希未变（0 个下载任务）时误判“无文件可校验”而安装失败。
	const TArray<FHotUpdateContainerInfo>& ContainersToVerify =
		CachedServerManifest.Containers.Num() > 0 ? CachedServerManifest.Containers : VersionCheckResult.UpdateContainers;
	for (const FHotUpdateContainerInfo& Container : ContainersToVerify)
	{
		FString ContainerSaveDir = Container.Version.IsEmpty() ? BaseSaveDir / LatestVersion.ToString() : BaseSaveDir / Container.Version;

		auto VerifyContainerFile = [&](const FHotUpdateFileInfo& File)
		{
			if (!File.Path.IsEmpty())
			{
				if (VerifyFile(ContainerSaveDir / File.Path, File.Size, File.Hash))
				{
					++VerifiedCount;
				}
				else
				{
					++FailedCount;
				}
			}
		};
		VerifyContainerFile(Container.UtocFile);
		VerifyContainerFile(Container.UcasFile);
		VerifyContainerFile(Container.PakFile);
		for (const FHotUpdateFileInfo& File : Container.AdditionalFiles)
		{
			VerifyContainerFile(File);
		}
	}

	if (ContainersToVerify.Num() == 0)
	{
		UE_LOG(LogHotUpdate, Log, TEXT("Manifest has no container files to verify"));
		return true;
	}

	UE_LOG(LogHotUpdate, Log, TEXT("Verification complete: %d verified, %d failed"), VerifiedCount, FailedCount);
	return FailedCount == 0;
}

bool UHotUpdateManager::ResolveLocalManifest(
	FString& OutManifestJson,
	FString& OutLocalSourceRoot,
	FString& OutLocalManifestDir,
	FString& OutErrorMessage) const
{
	const UHotUpdateSettings* Settings = UHotUpdateSettings::Get();
	if (!Settings)
	{
		OutErrorMessage = TEXT("HotUpdate settings are unavailable");
		return false;
	}

	const FString SourcePath = NormalizeLocalPath(Settings->GetLocalSourceFullPath());
	const FString PlatformName = FPlatformProperties::PlatformName();
	IPlatformFile& PlatformFile = FPlatformFileManager::Get().GetPlatformFile();

	auto LoadValidManifest = [](const FString& FilePath, FString& OutJson, FHotUpdateManifest& OutManifest) -> bool
	{
		if (!FFileHelper::LoadFileToString(OutJson, *FilePath))
		{
			return false;
		}
		if (!UHotUpdateFileUtils::ParseManifestFromJson(OutJson, OutManifest))
		{
			return false;
		}
		return OutManifest.VersionInfo.bIsValid;
	};

	FString SourceRoot;
	FString LatestJsonPath;
	FString ManifestPath;

	if (PlatformFile.FileExists(*SourcePath))
	{
		SourceRoot = FPaths::GetPath(SourcePath);
		if (FPaths::GetCleanFilename(SourcePath).Equals(TEXT("latest.json"), ESearchCase::IgnoreCase))
		{
			LatestJsonPath = SourcePath;
		}
		else
		{
			ManifestPath = SourcePath;
		}
	}
	else if (PlatformFile.DirectoryExists(*SourcePath))
	{
		SourceRoot = SourcePath;
		if (PlatformFile.FileExists(*(SourcePath / TEXT("latest.json"))))
		{
			LatestJsonPath = SourcePath / TEXT("latest.json");
		}
		else if (PlatformFile.FileExists(*(SourcePath / TEXT("manifest.json"))))
		{
			ManifestPath = SourcePath / TEXT("manifest.json");
		}
	}
	else
	{
		OutErrorMessage = FString::Printf(TEXT("本地热更资源路径不存在: %s"), *SourcePath);
		return false;
	}

	if (!LatestJsonPath.IsEmpty())
	{
		FString LatestJson;
		TSharedPtr<FJsonObject> LatestObject;
		if (!FFileHelper::LoadFileToString(LatestJson, *LatestJsonPath)
			|| !FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(LatestJson), LatestObject)
			|| !LatestObject.IsValid())
		{
			OutErrorMessage = FString::Printf(TEXT("无法解析本地 latest.json: %s"), *LatestJsonPath);
			return false;
		}

		const TSharedPtr<FJsonObject>* PlatformsObject = nullptr;
		if (!LatestObject->TryGetObjectField(TEXT("platforms"), PlatformsObject) || !PlatformsObject || !PlatformsObject->IsValid())
		{
			// 兼容 latest.json 本身就是完整 manifest 的情况
			ManifestPath = LatestJsonPath;
		}
		else
		{
			const TSharedPtr<FJsonObject>* PlatformObject = nullptr;
			FString FoundManifestUrl;
			if (!(*PlatformsObject)->TryGetObjectField(PlatformName, PlatformObject) || !PlatformObject || !PlatformObject->IsValid()
				|| !(*PlatformObject)->TryGetStringField(TEXT("manifestUrl"), FoundManifestUrl) || FoundManifestUrl.IsEmpty())
			{
				OutErrorMessage = FString::Printf(TEXT("本地 latest.json 中未找到平台 %s 的 manifestUrl (%s)"), *PlatformName, *LatestJsonPath);
				return false;
			}

			FString NormalizedUrl = FoundManifestUrl;
			NormalizedUrl.ReplaceInline(TEXT("\\"), TEXT("/"));
			TArray<FString> Candidates;
			auto AddCandidate = [&Candidates](const FString& Path)
			{
				if (!Path.IsEmpty())
				{
					Candidates.AddUnique(NormalizeLocalPath(Path));
				}
			};

			if (NormalizedUrl.StartsWith(TEXT("file://"), ESearchCase::IgnoreCase))
			{
				FString LocalFilePath = NormalizedUrl.Mid(7);
				AddCandidate(LocalFilePath);
				if (LocalFilePath.Len() > 2 && LocalFilePath[0] == TEXT('/') && LocalFilePath[2] == TEXT(':'))
				{
					AddCandidate(LocalFilePath.Mid(1));
				}
			}
			else if (!NormalizedUrl.StartsWith(TEXT("http://"), ESearchCase::IgnoreCase)
				&& !NormalizedUrl.StartsWith(TEXT("https://"), ESearchCase::IgnoreCase)
				&& !FPaths::IsRelative(NormalizedUrl))
			{
				AddCandidate(NormalizedUrl);
			}

			FString RelativePath;
			if (!Settings->ResourceBaseUrl.IsEmpty() && NormalizedUrl.StartsWith(Settings->ResourceBaseUrl, ESearchCase::IgnoreCase))
			{
				RelativePath = NormalizedUrl.Mid(Settings->ResourceBaseUrl.Len());
			}
			else if (NormalizedUrl.StartsWith(TEXT("http://"), ESearchCase::IgnoreCase) || NormalizedUrl.StartsWith(TEXT("https://"), ESearchCase::IgnoreCase))
			{
				int32 SchemeIndex = INDEX_NONE;
				if (NormalizedUrl.FindChar(TEXT(':'), SchemeIndex))
				{
					const int32 SlashIndex = NormalizedUrl.Find(TEXT("/"), ESearchCase::CaseSensitive, ESearchDir::FromStart, SchemeIndex + 3);
					if (SlashIndex != INDEX_NONE)
					{
						RelativePath = NormalizedUrl.Mid(SlashIndex + 1);
					}
				}
			}
			else
			{
				RelativePath = NormalizedUrl;
			}
			while (RelativePath.StartsWith(TEXT("/")))
			{
				RelativePath.RightChopInline(1);
			}

			if (!RelativePath.IsEmpty())
			{
				AddCandidate(SourceRoot / RelativePath);

				TArray<FString> Segments;
				RelativePath.ParseIntoArray(Segments, TEXT("/"), true);
				if (Segments.Num() >= 3)
				{
					AddCandidate(SourceRoot / Segments[Segments.Num() - 3] / Segments[Segments.Num() - 2] / Segments[Segments.Num() - 1]);
				}
				if (Segments.Num() >= 2)
				{
					AddCandidate(SourceRoot / Segments[Segments.Num() - 2] / Segments[Segments.Num() - 1]);
				}
			}

			for (const FString& Candidate : Candidates)
			{
				if (PlatformFile.FileExists(*Candidate))
				{
					ManifestPath = Candidate;
					break;
				}
			}

			if (ManifestPath.IsEmpty())
			{
				OutErrorMessage = FString::Printf(TEXT("在 %s 下找不到 latest.json 指向的清单 (%s)。请确认已完整拷贝版本资源目录"),
					*SourceRoot, *FoundManifestUrl);
				return false;
			}
		}
	}

	if (ManifestPath.IsEmpty())
	{
		// 未提供 latest.json / 根 manifest.json 时，递归搜索 manifest.json，优先当前平台并取最高版本
		TArray<FString> FoundManifests;
		IFileManager::Get().FindFilesRecursive(FoundManifests, *SourceRoot, TEXT("manifest.json"), true, false, true);

		TArray<FString> PlatformManifests;
		for (const FString& Found : FoundManifests)
		{
			if (FPaths::GetCleanFilename(FPaths::GetPath(Found)).Equals(PlatformName, ESearchCase::IgnoreCase))
			{
				PlatformManifests.Add(Found);
			}
		}
		const TArray<FString>& Candidates = PlatformManifests.Num() > 0 ? PlatformManifests : FoundManifests;

		FString BestJson;
		FHotUpdateManifest BestManifest;
		for (const FString& Candidate : Candidates)
		{
			FString CandidateJson;
			FHotUpdateManifest CandidateManifest;
			if (LoadValidManifest(Candidate, CandidateJson, CandidateManifest)
				&& (ManifestPath.IsEmpty() || CandidateManifest.VersionInfo > BestManifest.VersionInfo))
			{
				ManifestPath = Candidate;
				BestJson = MoveTemp(CandidateJson);
				BestManifest = MoveTemp(CandidateManifest);
			}
		}

		if (ManifestPath.IsEmpty())
		{
			OutErrorMessage = FString::Printf(TEXT("本地热更目录中未找到有效的 manifest.json: %s。支持拷贝服务器目录（latest.json + <版本>/<平台>/...）或单个清单目录"),
				*SourceRoot);
			return false;
		}

		OutManifestJson = MoveTemp(BestJson);
	}
	else
	{
		FHotUpdateManifest ParsedManifest;
		if (!LoadValidManifest(ManifestPath, OutManifestJson, ParsedManifest))
		{
			OutErrorMessage = FString::Printf(TEXT("无法读取或解析本地 manifest.json（或版本号无效）: %s"), *ManifestPath);
			return false;
		}
	}

	OutLocalSourceRoot = SourceRoot;
	OutLocalManifestDir = FPaths::GetPath(ManifestPath);
	OutManifestJson.TrimStartAndEndInline();

	// 标准服务器目录结构 <root>/<version>/<platform>/manifest.json：LocalSourceRoot 记录 <root> 以支持链式容器
	if (FPaths::GetCleanFilename(OutLocalManifestDir).Equals(PlatformName, ESearchCase::IgnoreCase))
	{
		const FString VersionDir = FPaths::GetCleanFilename(FPaths::GetPath(OutLocalManifestDir));
		if (VersionDir.IsNumeric() || VersionDir.Contains(TEXT(".")))
		{
			OutLocalSourceRoot = FPaths::GetPath(FPaths::GetPath(OutLocalManifestDir));
		}
	}

	UE_LOG(LogHotUpdate, Log, TEXT("Resolved local manifest dir: %s, local source root: %s"), *OutLocalManifestDir, *OutLocalSourceRoot);
	return true;
}

bool UHotUpdateManager::StartLocalCopy()
{
	const UHotUpdateSettings* Settings = UHotUpdateSettings::Get();
	if (!Settings)
	{
		return false;
	}

	IPlatformFile& PlatformFile = FPlatformFileManager::Get().GetPlatformFile();
	const FString BaseSaveDir = Settings->GetLocalPakFullPath();
	const FString PlatformName = FPlatformProperties::PlatformName();

	auto FailBeforeCopy = [this](const FString& Message) -> bool
	{
		UE_LOG(LogHotUpdate, Error, TEXT("Local copy preflight failed: %s"), *Message);
		FailDownload(EHotUpdateError::LocalSourceError, Message);
		return false;
	};

	TArray<FLocalCopyTask> Tasks;
	int64 TotalBytes = 0;

	auto AddFileTask = [&](const FHotUpdateContainerInfo& Container, const FHotUpdateFileInfo& File) -> bool
	{
		if (File.Path.IsEmpty())
		{
			return true;
		}
		if (!IsSafeRelativeFilePath(File.Path))
		{
			return FailBeforeCopy(FString::Printf(TEXT("清单包含非法相对路径: %s"), *File.Path));
		}

		const FString ContainerSaveDir = Container.Version.IsEmpty()
			? BaseSaveDir / LatestVersion.ToString()
			: BaseSaveDir / Container.Version;

		FString SourcePath;
		TArray<FString> SourceCandidates;
		if (!Container.Version.IsEmpty())
		{
			SourceCandidates.Add(FlowContext.LocalSourceRoot / Container.Version / PlatformName / File.Path);
		}
		SourceCandidates.Add(FlowContext.LocalManifestDir / File.Path);
		SourceCandidates.Add(FlowContext.LocalSourceRoot / File.Path);

		for (const FString& Candidate : SourceCandidates)
		{
			const FString NormalizedCandidate = NormalizeLocalPath(Candidate);
			if (PlatformFile.FileExists(*NormalizedCandidate))
			{
				SourcePath = NormalizedCandidate;
				break;
			}
		}

		if (SourcePath.IsEmpty())
		{
			return FailBeforeCopy(FString::Printf(TEXT("本地源目录缺少热更文件（容器 %s）: %s。请检查是否已完整拷贝 Paks 目录"),
				*Container.ContainerName, *File.Path));
		}

		const int64 ActualSourceSize = PlatformFile.FileSize(*SourcePath);
		if (File.Size > 0 && ActualSourceSize != File.Size)
		{
			return FailBeforeCopy(FString::Printf(TEXT("本地源文件大小不符: %s（期望 %lld，实际 %lld），文件可能尚未拷贝完整"),
				*SourcePath, File.Size, ActualSourceSize));
		}

		FLocalCopyTask Task;
		Task.SourcePath = MoveTemp(SourcePath);
		Task.DestPath = NormalizeLocalPath(ContainerSaveDir / File.Path);
		Task.TempPath = Task.DestPath + TEXT(".localtmp");
		Task.ExpectedSize = FMath::Max<int64>(0, File.Size);
		Task.ExpectedHash = File.Hash;
		TotalBytes += Task.ExpectedSize;
		Tasks.Add(MoveTemp(Task));
		return true;
	};

	for (const FHotUpdateContainerInfo& Container : VersionCheckResult.UpdateContainers)
	{
		if (!AddFileTask(Container, Container.UtocFile)
			|| !AddFileTask(Container, Container.UcasFile)
			|| !AddFileTask(Container, Container.PakFile))
		{
			return false;
		}
		for (const FHotUpdateFileInfo& File : Container.AdditionalFiles)
		{
			if (!AddFileTask(Container, File))
			{
				return false;
			}
		}
	}

	if (Tasks.Num() == 0)
	{
		HandleDownloadComplete(true, TEXT(""));
		return true;
	}

	if (LocalCopyCancelFlag.IsValid())
	{
		LocalCopyCancelFlag->store(true);
	}

	TSharedPtr<std::atomic<bool>> CancelFlag = MakeShared<std::atomic<bool>>(false);
	LocalCopyCancelFlag = CancelFlag;
	const int32 TotalFiles = Tasks.Num();
	const double StartSeconds = FPlatformTime::Seconds();

	DownloadProgress = FHotUpdateProgress();
	DownloadProgress.TotalBytes = TotalBytes;
	DownloadProgress.TotalFiles = TotalFiles;
	SetState(EHotUpdateState::Downloading);
	OnDownloadProgress.Broadcast(DownloadProgress);

	UE_LOG(LogHotUpdate, Log, TEXT("Starting local file copy: %d files, %lld bytes into %s"), TotalFiles, TotalBytes, *BaseSaveDir);

	TWeakObjectPtr<UHotUpdateManager> WeakThis(this);
	Async(EAsyncExecution::ThreadPool, [WeakThis, CancelFlag, Tasks = MoveTemp(Tasks), TotalBytes, TotalFiles, StartSeconds]() mutable
	{
		IPlatformFile& PF = FPlatformFileManager::Get().GetPlatformFile();

		auto IsFileValid = [&PF](const FString& Path, int64 ExpectedSize, const FString& ExpectedHash) -> bool
		{
			if (!PF.FileExists(*Path) || (ExpectedSize > 0 && PF.FileSize(*Path) != ExpectedSize))
			{
				return false;
			}
			if (!ExpectedHash.IsEmpty())
			{
				const FString ActualHash = UHotUpdateFileUtils::CalculateFileHash(Path);
				return ActualHash.Equals(ExpectedHash, ESearchCase::IgnoreCase);
			}
			return true;
		};

		auto PostProgress = [WeakThis, CancelFlag, TotalBytes, TotalFiles, StartSeconds](int64 CompletedBytes, int32 CompletedFiles)
		{
			AsyncTask(ENamedThreads::GameThread, [WeakThis, CancelFlag, CompletedBytes, CompletedFiles, TotalBytes, TotalFiles, StartSeconds]()
			{
				UHotUpdateManager* Self = WeakThis.Get();
				if (!Self || CancelFlag->load())
				{
					return;
				}
				FHotUpdateProgress Progress;
				Progress.DownloadedBytes = CompletedBytes;
				Progress.TotalBytes = TotalBytes;
				Progress.TotalFiles = TotalFiles;
				Progress.CurrentFileIndex = CompletedFiles;
				const double Elapsed = FMath::Max(0.001, FPlatformTime::Seconds() - StartSeconds);
				Progress.DownloadSpeed = static_cast<float>(CompletedBytes / Elapsed);
				Progress.RemainingTime = Progress.DownloadSpeed > 0.0f
					? static_cast<float>((TotalBytes - CompletedBytes) / Progress.DownloadSpeed)
					: 0.0f;
				Self->DownloadProgress = Progress;
				Self->OnDownloadProgress.Broadcast(Progress);
			});
		};

		auto Finish = [WeakThis, CancelFlag](bool bSuccess, const FString& Message)
		{
			AsyncTask(ENamedThreads::GameThread, [WeakThis, CancelFlag, bSuccess, Message]()
			{
				UHotUpdateManager* Self = WeakThis.Get();
				if (!Self || CancelFlag->load())
				{
					return;
				}
				Self->LocalCopyCancelFlag.Reset();
				Self->HandleDownloadComplete(bSuccess, Message);
			});
		};

		int64 CompletedBytes = 0;
		int32 CompletedFiles = 0;
		for (const FLocalCopyTask& Task : Tasks)
		{
			if (CancelFlag->load())
			{
				return;
			}

			if (IsFileValid(Task.DestPath, Task.ExpectedSize, Task.ExpectedHash))
			{
				CompletedBytes += Task.ExpectedSize;
				CompletedFiles++;
				PostProgress(CompletedBytes, CompletedFiles);
				continue;
			}

			PF.CreateDirectoryTree(*FPaths::GetPath(Task.DestPath));
			if (PF.FileExists(*Task.TempPath))
			{
				PF.DeleteFile(*Task.TempPath);
			}

			if (!PF.CopyFile(*Task.TempPath, *Task.SourcePath))
			{
				Finish(false, FString::Printf(TEXT("本地文件复制失败: %s"), *Task.SourcePath));
				return;
			}

			if (CancelFlag->load())
			{
				PF.DeleteFile(*Task.TempPath);
				return;
			}

			const int64 TempSize = PF.FileSize(*Task.TempPath);
			if (Task.ExpectedSize > 0 && TempSize != Task.ExpectedSize)
			{
				PF.DeleteFile(*Task.TempPath);
				Finish(false, FString::Printf(TEXT("本地复制后文件大小不符: %s（期望 %lld，实际 %lld）"), *Task.DestPath, Task.ExpectedSize, TempSize));
				return;
			}

			if (PF.FileExists(*Task.DestPath))
			{
				PF.DeleteFile(*Task.DestPath);
			}
			if (!PF.MoveFile(*Task.DestPath, *Task.TempPath))
			{
				PF.DeleteFile(*Task.TempPath);
				Finish(false, FString::Printf(TEXT("无法写入本地热更目标文件: %s"), *Task.DestPath));
				return;
			}

			CompletedBytes += Task.ExpectedSize;
			CompletedFiles++;
			PostProgress(CompletedBytes, CompletedFiles);
		}

		Finish(true, TEXT(""));
	});

	return true;
}

void UHotUpdateManager::HandleDownloadProgress(const FHotUpdateProgress& Progress)
{
	if (!bInitialized)
	{
		return;
	}
	DownloadProgress = Progress;
	OnDownloadProgress.Broadcast(Progress);
}

void UHotUpdateManager::HandleDownloadComplete(bool bSuccess, const FString& ErrorMessage)
{
	if (!bInitialized)
	{
		return;
	}

	if (!bSuccess)
	{
		UE_LOG(LogHotUpdate, Error, TEXT("Download failed: %s"), *ErrorMessage);
		FailDownload(EHotUpdateError::DownloadFailed, ErrorMessage);
		return;
	}

	UE_LOG(LogHotUpdate, Log, TEXT("Download completed successfully"));
	TSharedPtr<FControlFlowNode> DownloadStep = MoveTemp(FlowContext.DownloadFlowHandle);
	SetState(EHotUpdateState::Downloaded);
	OnDownloadComplete.Broadcast(true);
	if (DownloadStep.IsValid())
	{
		DownloadStep->ContinueFlow();
	}
}

void UHotUpdateManager::FailDownload(EHotUpdateError ErrorType, const FString& ErrorMessage)
{
	VersionCheckResult.ErrorCode = ErrorType;
	VersionCheckResult.ErrorMessage = ErrorMessage;
	SetState(EHotUpdateState::Failed);
	FlowContext.DownloadFlowHandle.Reset();
	if (FlowContext.Flow.IsValid() && FlowContext.Flow->IsRunning())
	{
		FlowContext.Flow->CancelFlow();
	}
	OnDownloadComplete.Broadcast(false);
	OnError.Broadcast(ErrorType, ErrorMessage);
}

void UHotUpdateManager::CalculateIncrementalDownload(
	const FHotUpdateManifest& ServerManifest,
	const FHotUpdateManifest& LocalManifest,
	FHotUpdateVersionCheckResult& OutResult)
{
	// 构建本地 Container 索引（ContainerName -> Container）
	TMap<FString, const FHotUpdateContainerInfo*> LocalContainerIndex;
	for (const FHotUpdateContainerInfo& Container : LocalManifest.Containers)
	{
		LocalContainerIndex.Add(Container.ContainerName, &Container);
	}

	// 遍历服务端 Containers，分析差异
	for (const FHotUpdateContainerInfo& ServerContainer : ServerManifest.Containers)
	{
		const FHotUpdateContainerInfo* const* LocalContainerPtr = LocalContainerIndex.Find(ServerContainer.ContainerName);

		bool bNeedDownload = false;
		FString Reason;

		if (LocalContainerPtr == nullptr)
		{
			// 新增 Container
			bNeedDownload = true;
			Reason = TEXT("new container");
			OutResult.AddedContainerCount++;
		}
		else
		{
			const FHotUpdateContainerInfo* LocalContainer = *LocalContainerPtr;

			// 独立对比所有 Hash，收集所有变更原因
			TArray<FString> ChangeReasons;
			if (LocalContainer->UcasFile.Hash != ServerContainer.UcasFile.Hash)
			{
				ChangeReasons.Add(TEXT("ucas hash changed"));
			}
			if (LocalContainer->UtocFile.Hash != ServerContainer.UtocFile.Hash)
			{
				ChangeReasons.Add(TEXT("utoc hash changed"));
			}
			if (!ServerContainer.PakFile.Hash.IsEmpty() &&
				LocalContainer->PakFile.Hash != ServerContainer.PakFile.Hash)
			{
				ChangeReasons.Add(TEXT("pak hash changed"));
			}
			if (!AreAdditionalFilesEquivalent(LocalContainer->AdditionalFiles, ServerContainer.AdditionalFiles))
			{
				ChangeReasons.Add(TEXT("additional files changed"));
			}

			if (ChangeReasons.Num() > 0)
			{
				bNeedDownload = true;
				Reason = FString::Join(ChangeReasons, TEXT(", "));
				OutResult.ModifiedContainerCount++;
			}
		}

		if (bNeedDownload)
		{
			OutResult.UpdateContainers.Add(ServerContainer);
			int64 ContainerSize = ServerContainer.GetTotalSize();
			OutResult.IncrementalDownloadSize += ContainerSize;

			UE_LOG(LogHotUpdate, Log, TEXT("Need download container: %s (reason: %s, size: %.2f MB)"),
				*ServerContainer.ContainerName, *Reason,
				ContainerSize / (1024.0 * 1024.0));
		}
		else
		{
			OutResult.SkippedContainerCount++;
			OutResult.SkippedTotalSize += ServerContainer.GetTotalSize();
			UE_LOG(LogHotUpdate, Verbose, TEXT("Skipped container: %s (unchanged)"),
				*ServerContainer.ContainerName);
		}
	}

	// 检测已删除的 Container（存在于本地但不在服务端）
	TSet<FString> ServerContainerNames;
	for (const FHotUpdateContainerInfo& ServerContainer : ServerManifest.Containers)
	{
		ServerContainerNames.Add(ServerContainer.ContainerName);
	}
	for (const FHotUpdateContainerInfo& LocalContainer : LocalManifest.Containers)
	{
		if (!ServerContainerNames.Contains(LocalContainer.ContainerName))
		{
			OutResult.DeletedContainerCount++;
			UE_LOG(LogHotUpdate, Verbose, TEXT("Deleted container: %s"),
				*LocalContainer.ContainerName);
		}
	}

	UE_LOG(LogHotUpdate, Log, TEXT("Incremental analysis complete: %d added, %d modified, %d deleted, %d skipped"),
		OutResult.AddedContainerCount, OutResult.ModifiedContainerCount, OutResult.DeletedContainerCount, OutResult.SkippedContainerCount);

	UE_LOG(LogHotUpdate, Log, TEXT("Required containers: %d, total download size: %.2f MB"),
		OutResult.UpdateContainers.Num(), OutResult.IncrementalDownloadSize / (1024.0 * 1024.0));
}

// ============================================================
// Flow 控制
// ============================================================
void UHotUpdateManager::StartFlow()
{
	// 取消正在运行的旧 Flow
	if (FlowContext.Flow.IsValid() && FlowContext.Flow->IsRunning())
	{
		UE_LOG(LogHotUpdate, Log, TEXT("Flow: Cancelling previous flow"));
		FlowContext.Flow->CancelFlow();
	}

	if (LocalCopyCancelFlag.IsValid())
	{
		LocalCopyCancelFlag->store(true);
		LocalCopyCancelFlag.Reset();
	}

	// 重置所有中间状态
	FlowContext.Reset();
	VersionCheckResult = FHotUpdateVersionCheckResult();
	DownloadProgress = FHotUpdateProgress();

	// 构建并启动 Flow
	BuildFlow();
	FlowContext.Flow->ExecuteFlow();
}

void UHotUpdateManager::BuildFlow()
{
	FlowContext.Flow = MakeShared<FControlFlow>(TEXT("HotUpdate"));

	FlowContext.Flow->QueueStep(TEXT("FetchLatest"), this, &UHotUpdateManager::StepFetchLatest)
		.QueueStep(TEXT("FetchManifest"), this, &UHotUpdateManager::StepFetchManifest)
		.QueueStep(TEXT("ProcessVersionCheck"), this, &UHotUpdateManager::StepProcessVersionCheck)
		.QueueStep(TEXT("Download"), this, &UHotUpdateManager::StepDownload)
		.QueueStep(TEXT("Apply"), this, &UHotUpdateManager::StepApply);

	FlowContext.Flow->OnFlowComplete().AddUObject(this, &UHotUpdateManager::OnFlowComplete);
	FlowContext.Flow->OnFlowCancel().AddUObject(this, &UHotUpdateManager::OnFlowCancel);
}

// ============================================================
// Step 1: 请求 latest.json
// ============================================================
void UHotUpdateManager::StepFetchLatest(FControlFlowNodeRef FlowHandle)
{
	FlowContext.LatestFlowHandle = FlowHandle;
	SetState(EHotUpdateState::CheckingVersion);

	if (ActiveUpdateMode == EHotUpdateMode::Local)
	{
		FString LocalError;
		if (!ResolveLocalManifest(FlowContext.ManifestJsonBody, FlowContext.LocalSourceRoot, FlowContext.LocalManifestDir, LocalError))
		{
			FailFlowAndNotify(EHotUpdateError::LocalSourceError, LocalError, FlowHandle);
			return;
		}

		UE_LOG(LogHotUpdate, Log, TEXT("Flow: Loaded local manifest, skipping remote latest/manifest fetch"));
		if (FlowContext.LatestFlowHandle.IsValid())
		{
			FlowContext.LatestFlowHandle->ContinueFlow();
			FlowContext.LatestFlowHandle.Reset();
		}
		return;
	}

	const UHotUpdateSettings* Settings = UHotUpdateSettings::Get();
	if (!Settings)
	{
		FailFlowAndNotify(EHotUpdateError::EmptyUrl, TEXT("Settings not available"), FlowHandle);
		return;
	}

	if (Settings->ManifestUrl.IsEmpty())
	{
		UE_LOG(LogHotUpdate, Warning, TEXT("Flow: ManifestUrl is empty"));
		FailFlowAndNotify(EHotUpdateError::EmptyUrl, TEXT("Manifest URL is empty"), FlowHandle);
		return;
	}

	FString UrlError;
	if (!UHotUpdateSettings::ValidateUrl(Settings->ManifestUrl, UrlError))
	{
		UE_LOG(LogHotUpdate, Error, TEXT("Flow: URL validation failed: %s"), *UrlError);
		FailFlowAndNotify(EHotUpdateError::InvalidUrl, UrlError, FlowHandle);
		return;
	}

	const TSharedRef<IHttpRequest> Request = FHttpModule::Get().CreateRequest();
	Request->SetURL(Settings->ManifestUrl);
	Request->SetVerb(TEXT("GET"));
	Request->SetTimeout(Settings->RequestTimeout);
	Request->SetHeader(TEXT("Content-Type"), TEXT("application/json"));
	Request->OnProcessRequestComplete().BindUObject(this, &UHotUpdateManager::OnLatestResponse);
	Request->ProcessRequest();

	UE_LOG(LogHotUpdate, Log, TEXT("Flow: Fetching latest version from %s"), *Settings->ManifestUrl);
}

void UHotUpdateManager::OnLatestResponse(TSharedPtr<IHttpRequest> Request, TSharedPtr<IHttpResponse> Response, bool bSuccess)
{
	const FString RequestError = GetVersionRequestError(Request, Response, bSuccess);
	if (!RequestError.IsEmpty())
	{
		UE_LOG(LogHotUpdate, Error, TEXT("Flow: Latest version fetch failed: %s"), *RequestError);
		FailFlowAndNotify(EHotUpdateError::NetworkError, TEXT("版本入口请求失败：") + RequestError, FlowContext.LatestFlowHandle);
		return;
	}

	FlowContext.LatestJsonResponse = Response->GetContentAsString();

	// 解析 latest.json，检查是否有 manifestUrl
	TSharedPtr<FJsonObject> JsonObject;
	TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(FlowContext.LatestJsonResponse);
	if (!FJsonSerializer::Deserialize(Reader, JsonObject) || !JsonObject.IsValid())
	{
		UE_LOG(LogHotUpdate, Error, TEXT("Flow: Failed to parse latest version response"));
		FailFlowAndNotify(EHotUpdateError::ParseError, TEXT("Invalid latest version format"), FlowContext.LatestFlowHandle);
		return;
	}

	// 查找 platforms[当前平台].manifestUrl
	const FString CurrentPlatform = FPlatformProperties::PlatformName();
	const TSharedPtr<FJsonObject>* PlatformsObj = nullptr;
	if (!JsonObject->TryGetObjectField(TEXT("platforms"), PlatformsObj) || !PlatformsObj)
	{
		UE_LOG(LogHotUpdate, Error, TEXT("Flow: latest.json missing 'platforms' field"));
		FailFlowAndNotify(EHotUpdateError::ParseError, TEXT("latest.json missing 'platforms' field"), FlowContext.LatestFlowHandle);
		return;
	}

	const TSharedPtr<FJsonObject>* PlatformObj = nullptr;
	if (!(*PlatformsObj)->TryGetObjectField(CurrentPlatform, PlatformObj) || !PlatformObj)
	{
		UE_LOG(LogHotUpdate, Error, TEXT("Flow: Platform '%s' not found in latest.json"), *CurrentPlatform);
		FailFlowAndNotify(EHotUpdateError::ParseError, FString::Printf(TEXT("Platform '%s' not supported"), *CurrentPlatform), FlowContext.LatestFlowHandle);
		return;
	}

	FString FoundManifestUrl;
	if (!(*PlatformObj)->TryGetStringField(TEXT("manifestUrl"), FoundManifestUrl) || FoundManifestUrl.IsEmpty())
	{
		UE_LOG(LogHotUpdate, Error, TEXT("Flow: Platform '%s' missing 'manifestUrl'"), *CurrentPlatform);
		FailFlowAndNotify(EHotUpdateError::ParseError, TEXT("Platform manifestUrl is empty"), FlowContext.LatestFlowHandle);
		return;
	}

	const FString& EffectiveUrl = Response->GetEffectiveURL();
	const FString& LatestUrl = EffectiveUrl.IsEmpty() ? Request->GetURL() : EffectiveUrl;
	FlowContext.ManifestUrl = HotUpdateUrl::ResolveManifest(LatestUrl, FoundManifestUrl);
	if (FlowContext.ManifestUrl.IsEmpty())
	{
		FailFlowAndNotify(EHotUpdateError::InvalidUrl, TEXT("Invalid platform manifestUrl"), FlowContext.LatestFlowHandle);
		return;
	}
	UE_LOG(LogHotUpdate, Log, TEXT("Flow: Resolved manifestUrl for %s: %s"), *CurrentPlatform, *FlowContext.ManifestUrl);

	if (FlowContext.LatestFlowHandle.IsValid())
	{
		FlowContext.LatestFlowHandle->ContinueFlow();
		FlowContext.LatestFlowHandle.Reset();
	}
}

// ============================================================
// Step 2: 请求 manifest.json（条件执行）
// ============================================================
void UHotUpdateManager::StepFetchManifest(FControlFlowNodeRef FlowHandle)
{
	FlowContext.ManifestFlowHandle = FlowHandle;

	if (ActiveUpdateMode == EHotUpdateMode::Local)
	{
		// 本地模式的 Manifest JSON 已在 StepFetchLatest 中读取完成
		if (FlowContext.ManifestFlowHandle.IsValid())
		{
			FlowContext.ManifestFlowHandle->ContinueFlow();
			FlowContext.ManifestFlowHandle.Reset();
		}
		return;
	}

	// Step1 存入 ManifestUrl（有 manifestUrl）或 ManifestJsonBody（无 manifestUrl 的向后兼容路径）
	if (!FlowContext.ManifestUrl.IsEmpty())
	{
		const FString Url = FlowContext.ManifestUrl;

		TSharedRef<IHttpRequest> Request = FHttpModule::Get().CreateRequest();
		Request->SetURL(Url);
		Request->SetVerb(TEXT("GET"));
		Request->SetTimeout(UHotUpdateSettings::Get()->RequestTimeout);
		Request->SetHeader(TEXT("Content-Type"), TEXT("application/json"));
		Request->OnProcessRequestComplete().BindUObject(this, &UHotUpdateManager::OnManifestResponse);
		Request->ProcessRequest();

		UE_LOG(LogHotUpdate, Log, TEXT("Flow: Fetching manifest from %s"), *Url);
		return;
	}

	// 已经是完整的 manifest JSON，直接继续
	UE_LOG(LogHotUpdate, Log, TEXT("Flow: Manifest already available, continuing"));
	if (FlowContext.ManifestFlowHandle.IsValid())
	{
		FlowContext.ManifestFlowHandle->ContinueFlow();
	}
}

void UHotUpdateManager::OnManifestResponse(TSharedPtr<IHttpRequest> Request, TSharedPtr<IHttpResponse> Response, bool bSuccess)
{
	const FString RequestError = GetVersionRequestError(Request, Response, bSuccess);
	if (!RequestError.IsEmpty())
	{
		UE_LOG(LogHotUpdate, Error, TEXT("Flow: Manifest fetch failed: %s"), *RequestError);
		FailFlowAndNotify(EHotUpdateError::NetworkError, TEXT("补丁清单请求失败：") + RequestError, FlowContext.ManifestFlowHandle);
		return;
	}

	int32 ResponseCode = Response->GetResponseCode();
	if (ResponseCode < 200 || ResponseCode >= 300)
	{
		UE_LOG(LogHotUpdate, Error, TEXT("Flow: Manifest fetch returned HTTP %d"), ResponseCode);
		FailFlowAndNotify(EHotUpdateError::NetworkError, FString::Printf(TEXT("Manifest request failed with HTTP %d"), ResponseCode), FlowContext.ManifestFlowHandle);
		return;
	}

	const FString& EffectiveUrl = Response->GetEffectiveURL();
	if (!EffectiveUrl.IsEmpty())
	{
		FlowContext.ManifestUrl = EffectiveUrl;
	}
	FlowContext.ManifestJsonBody = Response->GetContentAsString();

	if (FlowContext.ManifestFlowHandle.IsValid())
	{
		FlowContext.ManifestFlowHandle->ContinueFlow();
		FlowContext.ManifestFlowHandle.Reset();
	}
}

// ============================================================
// Step 3: 处理版本检查结果
// ============================================================
void UHotUpdateManager::StepProcessVersionCheck(FControlFlowNodeRef FlowHandle)
{
	// 解析 manifest
	FHotUpdateManifest ServerManifest;
	if (!UHotUpdateFileUtils::ParseManifestFromJson(FlowContext.ManifestJsonBody, ServerManifest))
	{
		UE_LOG(LogHotUpdate, Error, TEXT("Flow: Failed to parse manifest"));
		FailFlowAndNotify(EHotUpdateError::ParseError, TEXT("Invalid manifest format"), FlowHandle);
		return;
	}

	// 缓存服务器 Manifest
	CachedServerManifest = ServerManifest;

	// 版本校验
	FHotUpdateVersionInfo ServerVersion = ServerManifest.VersionInfo;
	if (!ServerVersion.bIsValid)
	{
		UE_LOG(LogHotUpdate, Error, TEXT("Flow: Invalid version info in manifest"));
		FailFlowAndNotify(EHotUpdateError::InvalidVersion, TEXT("Invalid version info in manifest"), FlowHandle);
		return;
	}

	// 重置结果，清除上次失败残留的 ErrorCode / ErrorMessage
	VersionCheckResult = FHotUpdateVersionCheckResult();
	LatestVersion = ServerVersion;
	VersionCheckResult.LatestVersion = ServerVersion;
	VersionCheckResult.CurrentVersion = CurrentVersion;

	// 比较版本
	VersionCheckResult.bHasUpdate = ServerVersion > CurrentVersion;
	FlowContext.bVersionCheckHasUpdate = VersionCheckResult.bHasUpdate;

	// 增量对比
	FHotUpdateManifest LocalManifest;

	if (VersionStorage && VersionStorage->LoadLocalManifest(LocalManifest))
	{
		CalculateIncrementalDownload(ServerManifest, LocalManifest, VersionCheckResult);
	}
	else
	{
		UE_LOG(LogHotUpdate, Log, TEXT("Flow: No local manifest, downloading all containers"));
		for (const FHotUpdateContainerInfo& Container : ServerManifest.Containers)
		{
			VersionCheckResult.UpdateContainers.Add(Container);
			VersionCheckResult.IncrementalDownloadSize += Container.GetTotalSize();
		}
		VersionCheckResult.AddedContainerCount = ServerManifest.Containers.Num();
	}

	UE_LOG(LogHotUpdate, Log, TEXT("Flow: Version check done - %s, %d containers to download"),
		*ServerVersion.ToString(), VersionCheckResult.UpdateContainers.Num());

	// 设置状态
	SetState(FlowContext.bVersionCheckHasUpdate ? EHotUpdateState::UpdateAvailable : EHotUpdateState::Idle);
	OnVersionCheckComplete.Broadcast(VersionCheckResult);

	FlowHandle->ContinueFlow();
}

// ============================================================
// Step 4: 下载
// ============================================================
void UHotUpdateManager::StepDownload(FControlFlowNodeRef FlowHandle)
{
	if (!FlowContext.bVersionCheckHasUpdate)
	{
		UE_LOG(LogHotUpdate, Log, TEXT("Flow: No update, skipping download"));
		FlowHandle->ContinueFlow();
		return;
	}

	// 如果下载已完成，直接跳过
	if (GetCurrentState() == EHotUpdateState::Downloaded)
	{
		UE_LOG(LogHotUpdate, Log, TEXT("Flow: Download already complete, skipping"));
		FlowHandle->ContinueFlow();
		return;
	}

	// 先保存节点，支持没有待下载文件时同步完成。
	FlowContext.DownloadFlowHandle = FlowHandle;

	const UHotUpdateSettings* Settings = UHotUpdateSettings::Get();
	if (!Settings || !Settings->bAutoDownload)
	{
		UE_LOG(LogHotUpdate, Log, TEXT("Flow: Waiting for user to start update"));
		return;
	}

	// 版本检查回调也可以启动文件传输。
	if (GetCurrentState() == EHotUpdateState::UpdateAvailable)
	{
		StartDownload();
	}
}

// ============================================================
// Step 5: 应用更新
// ============================================================
void UHotUpdateManager::StepApply(FControlFlowNodeRef FlowHandle)
{
	if (!FlowContext.bVersionCheckHasUpdate)
	{
		UE_LOG(LogHotUpdate, Log, TEXT("Flow: No update available, skipping apply"));
		FlowHandle->ContinueFlow();
		return;
	}

	if (!ApplyUpdate())
	{
		UE_LOG(LogHotUpdate, Error, TEXT("Flow: ApplyUpdate failed, cancelling flow"));
		FlowHandle->CancelFlow();
		return;
	}

	FlowHandle->ContinueFlow();
}

// ============================================================
// Flow 事件
// ============================================================
void UHotUpdateManager::OnFlowComplete()
{
	UE_LOG(LogHotUpdate, Log, TEXT("Flow: Flow completed"));
}

void UHotUpdateManager::OnFlowCancel()
{
	UE_LOG(LogHotUpdate, Log, TEXT("Flow: Flow cancelled"));
	if (CurrentState != EHotUpdateState::Failed)
	{
		SetState(EHotUpdateState::Idle);
	}
}

void UHotUpdateManager::FailFlowAndNotify(EHotUpdateError ErrorType, const FString& ErrorMessage, TSharedPtr<FControlFlowNode> FlowHandle)
{
	VersionCheckResult.ErrorMessage = ErrorMessage;
	VersionCheckResult.ErrorCode = ErrorType;
	SetState(EHotUpdateState::Failed);
	OnError.Broadcast(ErrorType, ErrorMessage);
	OnVersionCheckComplete.Broadcast(VersionCheckResult);

	// 清理所有 Flow Handle，防止悬空引用
	FlowContext.LatestFlowHandle.Reset();
	FlowContext.ManifestFlowHandle.Reset();
	FlowContext.DownloadFlowHandle.Reset();

	if (FlowHandle.IsValid())
	{
		FlowHandle->CancelFlow();
	}
}
