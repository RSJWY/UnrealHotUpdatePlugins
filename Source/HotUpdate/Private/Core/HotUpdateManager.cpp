// Copyright czm. All Rights Reserved.

#include "Core/HotUpdateManager.h"
#include "Core/HotUpdateIntegrity.h"
#include "Misc/App.h"
#include "Misc/ConfigCacheIni.h"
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
	bInitialized = true;
	RestoreLocalPackages();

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

	if (PakManager) UnmountManifest(ActiveManifest, ActiveRoot);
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

	ReadBasePackage();
	ActiveRoot = Settings.GetLocalPakFullPath();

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

void UHotUpdateManager::RestoreLocalPackages(int32 RecordIndex)
{
	SetStage(EHotUpdateStage::CheckingLocal, TEXT("正在读取已安装清单、检查兼容性和必要资源"));
	FHotUpdateManifest Manifest;
	FString Error;
	FGuid InstallId;
	const TArray<FString> Records = VersionStorage->GetInstallationRecords();
	FString RecordJson;
	const bool bLoaded = Records.IsValidIndex(RecordIndex)
		? FFileHelper::LoadFileToString(RecordJson, *Records[RecordIndex]) && UHotUpdateFileUtils::ParseManifestFromJson(RecordJson, Manifest)
		: Records.IsEmpty() && VersionStorage->LoadLocalManifest(Manifest);
	if (!bLoaded)
	{
		if (Records.IsValidIndex(RecordIndex + 1)) { RestoreLocalPackages(RecordIndex + 1); return; }
		ResourceStatus += TEXT("；没有完整可用的本地安装记录");
		ReportFallback(TEXT(""));
		ScheduleAutoCheck();
		return;
	}
	if (!bBaseIdentityValid || Manifest.InstallId.IsEmpty() || (!Manifest.InstallId.IsEmpty() && !FGuid::ParseExact(Manifest.InstallId, EGuidFormats::Digits, InstallId))
		|| !HotUpdateIntegrity::ValidateManifest(Manifest, BaseVersion, RequiredContainers, bMinimalPackage, Error, &RequiredContainerFiles))
	{
		if (Records.IsValidIndex(RecordIndex + 1)) { RestoreLocalPackages(RecordIndex + 1); return; }
		ResourceStatus += TEXT("；本地安装记录不兼容或缺少安装标识");
		ReportFallback(Error.IsEmpty() ? TEXT("本地安装标识无效") : Error);
		ScheduleAutoCheck();
		return;
	}
	const FString Root = VersionStorage->GetInstallationRoot(Manifest);
	if (RepairRoot.IsEmpty()) RepairRoot = Root;
	bLocalCheckRunning = true;
	VerifyAsync(Manifest, Root, EHotUpdateStage::VerifyingLocal, [this, Manifest, Root, RecordIndex](bool bValid, const FString& Reason)
	{
		FString Failure = Reason;
		if (bValid)
		{
			SetStage(EHotUpdateStage::RestoringLocal, TEXT("正在挂载已验证的本地资源"));
			PakManager->Initialize(Root);
			bValid = PakManager->MountManifestPaks(Manifest, Manifest.VersionInfo) == Manifest.Containers.Num();
			if (!bValid)
			{
				Failure = TEXT("本地资源挂载失败");
				if (!UnmountManifest(Manifest, Root))
				{
					bResourcesReady = false;
					ResourceStatus = TEXT("本地资源挂载失败且无法完全撤销，请重启修复");
					bLocalCheckRunning = false;
					ReportFallback(Failure);
					ScheduleAutoCheck();
					return;
				}
			}
		}
		if (bValid)
		{
			ActiveManifest = Manifest;
			ActiveRoot = Root;
			CurrentVersion = Manifest.VersionInfo;
			bResourcesReady = true;
			ResourceStatus = TEXT("可使用已校验的本地版本 ") + CurrentVersion.ToString();
		}
		bLocalCheckRunning = false;
		if (!bValid && VersionStorage->GetInstallationRecords().IsValidIndex(RecordIndex + 1))
		{
			RestoreLocalPackages(RecordIndex + 1);
			return;
		}
		if (!bValid) ResourceStatus += TEXT("；本地资源不可用: ") + Failure;
		ReportFallback(Failure);
		ScheduleAutoCheck();
	});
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
	if (VersionRequest)
	{
		VersionRequest->OnProcessRequestComplete().Unbind();
		VersionRequest->CancelRequest();
		VersionRequest.Reset();
	}
	++WorkGeneration;
	bVerificationRunning = false;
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
	if (bLocalCheckRunning || bVerificationRunning || CurrentState == EHotUpdateState::CheckingVersion
		|| CurrentState == EHotUpdateState::Downloading || CurrentState == EHotUpdateState::Paused
		|| CurrentState == EHotUpdateState::Installing) return;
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
	if (bLocalCheckRunning || bVerificationRunning || CurrentState == EHotUpdateState::CheckingVersion
		|| CurrentState == EHotUpdateState::Downloading || CurrentState == EHotUpdateState::Paused
		|| CurrentState == EHotUpdateState::UpdateAvailable || CurrentState == EHotUpdateState::Downloaded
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
	const FString SaveDir = CandidateRoot / ManifestVersion;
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
	if (bLocalCheckRunning || bVerificationRunning || CurrentState == EHotUpdateState::Installing) return;
	CancelAutoCheck();
	if (VersionRequest)
	{
		VersionRequest->OnProcessRequestComplete().Unbind();
		VersionRequest->CancelRequest();
		VersionRequest.Reset();
	}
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
	if (CurrentState != EHotUpdateState::Downloaded || bVerificationRunning) return false;
	SetState(EHotUpdateState::Installing);
	VerifyAsync(CachedServerManifest, CandidateRoot, EHotUpdateStage::VerifyingUpdate,
		[this](bool bValid, const FString& Error) { FinishApply(bValid, Error); });
	// Accepted asynchronously. OnApplyComplete announces the actual result.
	return true;
}

bool UHotUpdateManager::UnmountManifest(const FHotUpdateManifest& Manifest, const FString& Root)
{
	bool bSuccess = true;
	for (int32 Index = Manifest.Containers.Num() - 1; Index >= 0; --Index)
	{
		const FHotUpdateContainerInfo& Container = Manifest.Containers[Index];
		const FString Path = HotUpdateIntegrity::GetContainerDirectory(Root, Manifest, Container) / Container.PakFile.Path;
		if (PakManager->IsPakMounted(Path)) bSuccess = PakManager->UnmountPak(Path) && bSuccess;
	}
	return bSuccess;
}

void UHotUpdateManager::FinishApply(bool bSuccess, const FString& Error)
{
	TSharedPtr<FControlFlowNode> ApplyStep = MoveTemp(FlowContext.ApplyFlowHandle);
	FString Failure = Error;
	EHotUpdateError Type = bSuccess ? EHotUpdateError::InstallFailed : EHotUpdateError::VerificationFailed;
	if (bSuccess)
	{
		SetStage(EHotUpdateStage::Installing, TEXT("正在挂载完整资源并提交安装记录"));
		// No target-map entry can happen during this switch. Old files remain immutable.
		bSuccess = UnmountManifest(ActiveManifest, ActiveRoot);
		if (bSuccess)
		{
			PakManager->Initialize(CandidateRoot);
			bSuccess = PakManager->MountManifestPaks(CachedServerManifest, LatestVersion) == CachedServerManifest.Containers.Num();
		}
		if (!bSuccess) Failure = TEXT("完整资源挂载失败");
		if (bSuccess && !VersionStorage->CommitInstallation(CachedServerManifest))
		{
			bSuccess = false;
			Failure = TEXT("无法提交完整安装记录，已恢复之前的资源");
		}
		if (!bSuccess)
		{
			const bool bRolledBack = UnmountManifest(CachedServerManifest, CandidateRoot);
			PakManager->Initialize(ActiveRoot);
			if (PakManager->MountManifestPaks(ActiveManifest, CurrentVersion) != ActiveManifest.Containers.Num() || !bRolledBack)
			{
				bResourcesReady = false;
				ResourceStatus = TEXT("旧版本恢复挂载失败，需要重新启动修复");
			}
		}
	}
	if (bSuccess)
	{
		const FString PreviousInstallId = ActiveManifest.InstallId;
		ActiveManifest = CachedServerManifest;
		ActiveRoot = CandidateRoot;
		CurrentVersion = LatestVersion;
		bResourcesReady = true;
		ResourceStatus = TEXT("可使用已校验的本地版本 ") + CurrentVersion.ToString();
		CleanupOldVersions(PreviousInstallId);
		SetState(EHotUpdateState::Success);
	}
	else
	{
		VersionCheckResult.ErrorCode = Type;
		VersionCheckResult.ErrorMessage = Failure;
		SetState(EHotUpdateState::Failed);
	}
	OnApplyComplete.Broadcast(bSuccess, Failure);
	if (ApplyStep.IsValid())
	{
		if (bSuccess) ApplyStep->ContinueFlow(); else ApplyStep->CancelFlow();
	}
}

void UHotUpdateManager::CleanupOldVersions(const FString& PreviousInstallId) const
{
	if (!UHotUpdateSettings::Get()->bAutoCleanupOldVersions || !VersionStorage) return;
	const TArray<FString> Records = VersionStorage->GetInstallationRecords();
	TSet<FString> Keep;
	// Preserve the newly committed record and the previously validated runnable installation.
	for (const FString& Record : Records)
	{
		FString Json;
		FHotUpdateManifest Manifest;
		if (!FFileHelper::LoadFileToString(Json, *Record) || !UHotUpdateFileUtils::ParseManifestFromJson(Json, Manifest)) return;
		if (Manifest.InstallId == ActiveManifest.InstallId || Manifest.InstallId == PreviousInstallId) Keep.Add(Manifest.InstallId);
		else if (!IFileManager::Get().Delete(*Record)) return;
	}

	const FString Installs = UHotUpdateSettings::Get()->GetLocalPakFullPath() / TEXT("Installs");
	TArray<FString> Directories;
	IFileManager::Get().FindFiles(Directories, *(Installs / TEXT("*")), false, true);
	for (const FString& Directory : Directories)
	{
		FGuid Id;
		if (FGuid::ParseExact(Directory, EGuidFormats::Digits, Id) && !Keep.Contains(Directory))
			IFileManager::Get().DeleteDirectory(*(Installs / Directory), false, true);
	}
}

void UHotUpdateManager::SetState(EHotUpdateState NewState)
{
	if (CurrentState != NewState)
	{
		EHotUpdateState OldState = CurrentState;
		CurrentState = NewState;
		UE_LOG(LogHotUpdate, Log, TEXT("State changed: %d -> %d"), (int32)OldState, (int32)NewState);
		switch (NewState)
		{
		case EHotUpdateState::Idle: ReportFallback(TEXT("")); break;
		case EHotUpdateState::CheckingVersion:
			SetStage(EHotUpdateStage::CheckingUpdate, ActiveUpdateMode == EHotUpdateMode::Local ? TEXT("正在读取本地版本信息") : TEXT("正在获取版本入口")); break;
		case EHotUpdateState::UpdateAvailable:
			if (UHotUpdateSettings::Get()->bAutoDownload) SetStage(EHotUpdateStage::CheckingUpdate, TEXT("差异分析完成，准备自动安装更新"));
			else SetStage(EHotUpdateStage::AwaitingConfirmation, TEXT("等待确认下载或修复资源"), 0, 0, false);
			break;
		case EHotUpdateState::Downloading: SetStage(EHotUpdateStage::Transferring, TEXT("正在下载或复制完整版本所需资源")); break;
		case EHotUpdateState::Paused: SetStage(EHotUpdateStage::Paused, TEXT("传输已暂停"), DownloadProgress.DownloadedBytes, DownloadProgress.TotalBytes, false); break;
		case EHotUpdateState::Success: SetStage(EHotUpdateStage::Ready, ResourceStatus, 0, 0, false); break;
		case EHotUpdateState::Failed: ReportFallback(VersionCheckResult.ErrorMessage); break;
		default: break;
		}
		StageSnapshot.bResourcesReady = CanEnterGame();
		OnStateChanged.Broadcast(NewState);
	}
}

bool UHotUpdateManager::VerifyDownloadedFiles(FString& OutFailureReason)
{
	return HotUpdateIntegrity::VerifyManifest(CachedServerManifest, CandidateRoot, OutFailureReason);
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
	const FString BaseSaveDir = CandidateRoot;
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
				Self->HandleDownloadProgress(Progress);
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
	if (!bInitialized || (CurrentState != EHotUpdateState::Downloading && CurrentState != EHotUpdateState::Paused))
	{
		return;
	}
	DownloadProgress = Progress;
	const bool bPaused = CurrentState == EHotUpdateState::Paused;
	SetStage(bPaused ? EHotUpdateStage::Paused : EHotUpdateStage::Transferring,
		bPaused ? TEXT("传输已暂停") : TEXT("正在下载或复制资源"), Progress.DownloadedBytes, Progress.TotalBytes, !bPaused);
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
	if (VersionRequest)
	{
		VersionRequest->OnProcessRequestComplete().Unbind();
		VersionRequest->CancelRequest();
		VersionRequest.Reset();
	}
	if (Downloader) Downloader->CancelDownload(false);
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
	LatestVersion = FHotUpdateVersionInfo();
	CachedServerManifest = FHotUpdateManifest();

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
	VersionRequest = Request;
	Request->OnProcessRequestComplete().BindUObject(this, &UHotUpdateManager::OnLatestResponse);
	Request->ProcessRequest();

	UE_LOG(LogHotUpdate, Log, TEXT("Flow: Fetching latest version from %s"), *Settings->ManifestUrl);
}

void UHotUpdateManager::OnLatestResponse(TSharedPtr<IHttpRequest> Request, TSharedPtr<IHttpResponse> Response, bool bSuccess)
{
	if (!bInitialized || Request != VersionRequest) return;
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
		SetStage(EHotUpdateStage::CheckingUpdate, TEXT("正在获取资源清单"));
		const FString Url = FlowContext.ManifestUrl;

		TSharedRef<IHttpRequest> Request = FHttpModule::Get().CreateRequest();
		Request->SetURL(Url);
		Request->SetVerb(TEXT("GET"));
		Request->SetTimeout(UHotUpdateSettings::Get()->RequestTimeout);
		Request->SetHeader(TEXT("Content-Type"), TEXT("application/json"));
		VersionRequest = Request;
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
	if (!bInitialized || Request != VersionRequest) return;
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
	FHotUpdateManifest Server;
	FString Error;
	if (!bBaseIdentityValid || !UHotUpdateFileUtils::ParseManifestFromJson(FlowContext.ManifestJsonBody, Server)
		|| !Server.InstallId.IsEmpty()
		|| !HotUpdateIntegrity::ValidateManifest(Server, BaseVersion, RequiredContainers, bMinimalPackage, Error, &RequiredContainerFiles))
	{
		FailFlowAndNotify(EHotUpdateError::InvalidVersion, Error.IsEmpty() ? TEXT("无效的服务器清单") : Error, FlowHandle);
		return;
	}
	if (bResourcesReady && Server.VersionInfo < CurrentVersion)
	{
		FailFlowAndNotify(EHotUpdateError::InvalidVersion, TEXT("服务器资源版本低于已安装版本，保留当前可运行资源"), FlowHandle);
		return;
	}
	VersionCheckResult = FHotUpdateVersionCheckResult();
	LatestVersion = Server.VersionInfo;
	VersionCheckResult.CurrentVersion = CurrentVersion;
	VersionCheckResult.LatestVersion = LatestVersion;
	TArray<FString> SourceRoots;
	SourceRoots.AddUnique(ActiveRoot);
	if (!RepairRoot.IsEmpty()) SourceRoots.AddUnique(RepairRoot);
	if (!CandidateRoot.IsEmpty()) SourceRoots.AddUnique(CandidateRoot);
	CachedServerManifest = Server;
	CachedServerManifest.InstallId = FGuid::NewGuid().ToString(EGuidFormats::Digits);
	CandidateRoot = VersionStorage->GetInstallationRoot(CachedServerManifest);
	bVerificationRunning = true;
	SetStage(EHotUpdateStage::CheckingUpdate, TEXT("正在比对文件完整性，准备修复与增量列表"));
	const uint64 Generation = ++WorkGeneration;
	const FString DestRoot = CandidateRoot;
	const bool bVersionNeedsInstall = Server.VersionInfo > CurrentVersion || !bResourcesReady;
	TSet<FString> InstalledNames;
	for (const FHotUpdateContainerInfo& Container : ActiveManifest.Containers) InstalledNames.Add(Container.ContainerName);
	TWeakObjectPtr<UHotUpdateManager> WeakThis(this);
	Async(EAsyncExecution::ThreadPool, [WeakThis, Generation, Server, SourceRoots, DestRoot, FlowHandle, bVersionNeedsInstall, InstalledNames]()
	{
		FHotUpdateVersionCheckResult Result;
		TArray<TPair<FString, FString>> ReusePaths;
		FString PrepareError;
		int32 Completed = 0;
		for (const FHotUpdateContainerInfo& Container : Server.Containers)
		{
			bool bValid = true;
			FHotUpdateContainerInfo Missing = Container;
			for (const FHotUpdateFileInfo& File : HotUpdateIntegrity::GetFiles(Container))
			{
				FString Reason;
				FString Source;
				for (const FString& Root : SourceRoots)
				{
					const FString Candidate = HotUpdateIntegrity::GetContainerDirectory(Root, Server, Container) / File.Path;
					if (HotUpdateIntegrity::VerifyFile(Candidate, File, Reason)) { Source = Candidate; break; }
				}
				const FString Dest = HotUpdateIntegrity::GetContainerDirectory(DestRoot, Server, Container) / File.Path;
				if (!Source.IsEmpty())
				{
					ReusePaths.Emplace(Source, Dest);
					if (Missing.PakFile.Path == File.Path) Missing.PakFile = FHotUpdateFileInfo();
					if (Missing.UtocFile.Path == File.Path) Missing.UtocFile = FHotUpdateFileInfo();
					if (Missing.UcasFile.Path == File.Path) Missing.UcasFile = FHotUpdateFileInfo();
					Missing.AdditionalFiles.RemoveAll([&](const FHotUpdateFileInfo& Extra) { return Extra.Path == File.Path; });
				}
				else bValid = false;
			}
			if (bValid) { ++Result.SkippedContainerCount; Result.SkippedTotalSize += Container.GetTotalSize(); }
			else
			{
				Result.UpdateContainers.Add(Missing);
				if (InstalledNames.Contains(Container.ContainerName)) ++Result.ModifiedContainerCount; else ++Result.AddedContainerCount;
				Result.IncrementalDownloadSize += Missing.GetTotalSize();
			}
			++Completed;
			AsyncTask(ENamedThreads::GameThread, [WeakThis, Generation, Completed, Total = Server.Containers.Num()]()
			{
				if (UHotUpdateManager* Self = WeakThis.Get(); Self && Self->bInitialized && Self->WorkGeneration == Generation)
					Self->SetStage(EHotUpdateStage::CheckingUpdate, TEXT("正在比对文件完整性"), Completed, Total);
			});
		}
		for (const FString& Name : InstalledNames)
		{
			if (!Server.Containers.ContainsByPredicate([&](const FHotUpdateContainerInfo& Container) { return Container.ContainerName == Name; }))
				++Result.DeletedContainerCount;
		}
		if (bVersionNeedsInstall || !Result.UpdateContainers.IsEmpty())
		{
			int32 Copied = 0;
			for (const TPair<FString, FString>& Paths : ReusePaths)
			{
				IFileManager::Get().MakeDirectory(*FPaths::GetPath(Paths.Value), true);
				if (IFileManager::Get().Copy(*Paths.Value, *Paths.Key) != COPY_OK)
				{
					PrepareError = TEXT("无法为新安装复制已验证的文件，请检查磁盘空间与写入权限");
					break;
				}
				AsyncTask(ENamedThreads::GameThread, [WeakThis, Generation, Done = ++Copied, Total = ReusePaths.Num()]()
				{
					if (UHotUpdateManager* Self = WeakThis.Get(); Self && Self->bInitialized && Self->WorkGeneration == Generation)
						Self->SetStage(EHotUpdateStage::CheckingUpdate, TEXT("正在准备已验证的可复用文件"), Done, Total);
				});
			}
		}
		AsyncTask(ENamedThreads::GameThread, [WeakThis, Generation, Result, FlowHandle, PrepareError]() mutable
		{
			UHotUpdateManager* Self = WeakThis.Get();
			if (!Self || !Self->bInitialized || Self->WorkGeneration != Generation) return;
			Self->bVerificationRunning = false;
			if (!PrepareError.IsEmpty())
			{
				Self->FailFlowAndNotify(EHotUpdateError::LocalSourceError, PrepareError, FlowHandle);
				return;
			}
			Result.LatestVersion = Self->LatestVersion;
			Result.CurrentVersion = Self->CurrentVersion;
			Result.bHasUpdate = Self->LatestVersion > Self->CurrentVersion || !Result.UpdateContainers.IsEmpty() || !Self->bResourcesReady;
			Self->VersionCheckResult = Result;
			Self->FlowContext.bVersionCheckHasUpdate = Result.bHasUpdate;
			Self->SetState(Result.bHasUpdate ? EHotUpdateState::UpdateAvailable : EHotUpdateState::Idle);
			if (!Result.bHasUpdate) Self->SetStage(EHotUpdateStage::Ready, Self->ResourceStatus, 0, 0, false);
			Self->OnVersionCheckComplete.Broadcast(Result);
			FlowHandle->ContinueFlow();
		});
	});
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
	if (GetCurrentState() == EHotUpdateState::Downloaded || GetCurrentState() == EHotUpdateState::Installing || GetCurrentState() == EHotUpdateState::Success)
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

	if (CurrentState == EHotUpdateState::Success) { FlowHandle->ContinueFlow(); return; }
	FlowContext.ApplyFlowHandle = FlowHandle;
	// Existing widgets may start applying from OnDownloadComplete before the flow reaches this step.
	if (CurrentState == EHotUpdateState::Installing && bVerificationRunning) return;
	if (!ApplyUpdate()) FlowHandle->CancelFlow();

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

void UHotUpdateManager::ReadBasePackage()
{
	SetStage(EHotUpdateStage::ReadingBase, TEXT("正在读取基础版本和首包类型"));
	FString Json;
	TSharedPtr<FJsonObject> Object;
	const FString Path = FPaths::ProjectDir() / TEXT("HotUpdate/BasePackage.json");
	if (FFileHelper::LoadFileToString(Json, *Path))
	{
		TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(Json);
		FString Version, Platform;
		int32 Format = 0;
		bool bMinimal = true;
		const TArray<TSharedPtr<FJsonValue>>* Required = nullptr;
		if (FJsonSerializer::Deserialize(Reader, Object) && Object.IsValid()
			&& Object->TryGetNumberField(TEXT("formatVersion"), Format) && Format == 1
			&& Object->TryGetStringField(TEXT("baseVersion"), Version)
			&& Object->TryGetStringField(TEXT("platform"), Platform)
			&& Object->TryGetBoolField(TEXT("minimalPackage"), bMinimal)
			&& Object->TryGetArrayField(TEXT("requiredContainers"), Required))
		{
			BaseVersion = FHotUpdateVersionInfo::FromString(Version);
			BaseVersion.Platform = Platform;
			bMinimalPackage = bMinimal;
			for (const TSharedPtr<FJsonValue>& Value : *Required)
			{
				FString Name;
				if (!Value->TryGetString(Name) || Name.IsEmpty()) { BaseVersion.bIsValid = false; break; }
				RequiredContainers.AddUnique(Name);
			}
			const TSharedPtr<FJsonObject>* FileMap = nullptr;
			bool bFileDescriptionValid = Object->TryGetObjectField(TEXT("requiredContainerFiles"), FileMap);
			if (bFileDescriptionValid)
			{
				for (const FString& Name : RequiredContainers)
				{
					const TArray<TSharedPtr<FJsonValue>>* Files = nullptr;
					if (!(*FileMap)->TryGetArrayField(Name, Files) || Files->IsEmpty()) { bFileDescriptionValid = false; break; }
					for (const TSharedPtr<FJsonValue>& Value : *Files)
					{
						FString File;
						if (!Value->TryGetString(File) || !HotUpdateIntegrity::IsSafeRelativePath(File)) { bFileDescriptionValid = false; break; }
						RequiredContainerFiles.FindOrAdd(Name).AddUnique(File);
					}
				}
			}
			bBaseIdentityValid = BaseVersion.bIsValid && Platform == FPlatformProperties::PlatformName()
				&& (!bMinimalPackage || (!RequiredContainers.IsEmpty() && bFileDescriptionValid));
		}
	}
#if WITH_EDITOR
	// Explicit development-only behavior. Packaged builds without identity stay blocked.
	if (GIsEditor && !IFileManager::Get().FileExists(*Path))
	{
		FString Version = TEXT("1.0.0.0");
		GConfig->GetString(TEXT("/Script/EngineSettings.GeneralProjectSettings"), TEXT("ProjectVersion"), Version, GGameIni);
		BaseVersion = FHotUpdateVersionInfo::FromString(Version);
		BaseVersion.Platform = FPlatformProperties::PlatformName();
		bBaseIdentityValid = BaseVersion.bIsValid;
		bMinimalPackage = false;
		UE_LOG(LogHotUpdate, Log, TEXT("PIE/development: no embedded identity; using project version and editor resources"));
	}
#endif
	CurrentVersion = BaseVersion;
	bResourcesReady = bBaseIdentityValid && !bMinimalPackage;
	ResourceStatus = !bBaseIdentityValid ? TEXT("首包信息缺失或无效，请使用热更新工具重新构建首包")
		: (bMinimalPackage ? TEXT("最小包资源尚未补齐，需要联网更新或安装本地补丁") : TEXT("可使用首包自带资源，版本 ") + BaseVersion.ToString());
}

bool UHotUpdateManager::CanEnterGame() const
{
	return bResourcesReady && !bLocalCheckRunning && !bVerificationRunning && CurrentState != EHotUpdateState::Installing;
}

void UHotUpdateManager::SetStage(EHotUpdateStage Stage, const FString& Message, int64 Completed, int64 Total, bool bBusy)
{
	if (StageSnapshot.Stage != Stage || StageSnapshot.Message != Message)
		UE_LOG(LogHotUpdate, Log, TEXT("Stage=%s Ready=%s Base=%s Current=%s: %s"),
			*StaticEnum<EHotUpdateStage>()->GetNameStringByValue(static_cast<int64>(Stage)),
			CanEnterGame() ? TEXT("true") : TEXT("false"), *BaseVersion.ToString(), *CurrentVersion.ToString(), *Message);
	StageSnapshot.Stage = Stage;
	StageSnapshot.Message = Message;
	StageSnapshot.Completed = Completed;
	StageSnapshot.Total = Total;
	StageSnapshot.bBusy = bBusy;
	StageSnapshot.bResourcesReady = CanEnterGame();
	OnStageChanged.Broadcast(StageSnapshot);
}

void UHotUpdateManager::ReportFallback(const FString& Error)
{
	SetStage(bResourcesReady ? EHotUpdateStage::Fallback : EHotUpdateStage::Incomplete,
		(Error.IsEmpty() ? FString() : Error + TEXT("\n")) + ResourceStatus, 0, 0, false);
}

void UHotUpdateManager::VerifyAsync(const FHotUpdateManifest& Manifest, const FString& Root, EHotUpdateStage Stage,
	TFunction<void(bool, const FString&)> Completion)
{
	bVerificationRunning = true;
	const uint64 Generation = ++WorkGeneration;
	const FString Message = Stage == EHotUpdateStage::VerifyingLocal ? TEXT("正在校验本地完整资源") : TEXT("正在校验新版本完整资源");
	SetStage(Stage, Message);
	TWeakObjectPtr<UHotUpdateManager> WeakThis(this);
	Async(EAsyncExecution::ThreadPool, [WeakThis, Generation, Manifest, Root, Stage, Message, Completion = MoveTemp(Completion)]() mutable
	{
		FString Error;
		const bool bValid = HotUpdateIntegrity::VerifyManifest(Manifest, Root, Error,
			[WeakThis, Generation, Stage, Message](int32 Done, int32 Total)
			{
				AsyncTask(ENamedThreads::GameThread, [WeakThis, Generation, Stage, Message, Done, Total]()
				{
					if (UHotUpdateManager* Self = WeakThis.Get(); Self && Self->bInitialized && Self->WorkGeneration == Generation)
						Self->SetStage(Stage, Message, Done, Total);
				});
			});
		AsyncTask(ENamedThreads::GameThread, [WeakThis, Generation, bValid, Error, Completion = MoveTemp(Completion)]() mutable
		{
			UHotUpdateManager* Self = WeakThis.Get();
			if (!Self || !Self->bInitialized || Self->WorkGeneration != Generation) return;
			Self->bVerificationRunning = false;
			Completion(bValid, Error);
		});
	});
}
