// Copyright czm. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "HotUpdate.h"
#include <atomic>
#include "Containers/Ticker.h"
#include "Subsystems/GameInstanceSubsystem.h"
#include "ControlFlow.h"
#include "Core/HotUpdateTypes.h"
#include "HotUpdatePakManager.h"
#include "Core/HotUpdateVersionStorage.h"
#include "HotUpdateManager.generated.h"

class UHotUpdateDownloaderBase;
class UHotUpdateSettings;

/**
 * 热更新管理器
 *
 * 作为 GameInstanceSubsystem 运行，统一管理版本检查、下载、安装等流程
 * 使用方法：
 * 1. 通过 GameInstance 获取子系统
 * 2. 调用 CheckForUpdate 检查更新
 * 3. 监听事件回调处理结果
 * 4. 调用 StartDownload 开始下载
 * 5. 调用 ApplyUpdate 应用更新
 */
UCLASS()
class HOTUPDATE_API UHotUpdateManager : public UGameInstanceSubsystem
{
	GENERATED_BODY()

public:
	UHotUpdateManager();

	// == UGameInstanceSubsystem 接口 ==
	virtual void Initialize(FSubsystemCollectionBase& Collection) override;
	virtual void Deinitialize() override;

	// == 主要功能接口 ==

	/// 检查更新
	UFUNCTION(BlueprintCallable, Category = "HotUpdate|Main")
	void CheckForUpdate();

	/// 开始下载更新
	UFUNCTION(BlueprintCallable, Category = "HotUpdate|Main")
	bool StartDownload();

	/// 暂停下载
	UFUNCTION(BlueprintCallable, Category = "HotUpdate|Main")
	void PauseDownload();

	/// 恢复下载
	UFUNCTION(BlueprintCallable, Category = "HotUpdate|Main")
	void ResumeDownload();

	/// 取消下载
	UFUNCTION(BlueprintCallable, Category = "HotUpdate|Main")
	void CancelDownload();

	/// 异步校验并应用更新；返回是否受理，最终结果通过 OnApplyComplete 通知
	UFUNCTION(BlueprintCallable, Category = "HotUpdate|Main")
	bool ApplyUpdate();

	/// 设置更新模式（在 CheckForUpdate 前调用；忙碌状态下不可切换）
	UFUNCTION(BlueprintCallable, Category = "HotUpdate|Main")
	void SetUpdateMode(EHotUpdateMode NewMode);

	/// 获取当前更新模式
	UFUNCTION(BlueprintPure, Category = "HotUpdate|Main")
	EHotUpdateMode GetUpdateMode() const { return ActiveUpdateMode; }

	// == 状态查询 ==

	/// 获取当前状态
	UFUNCTION(BlueprintPure, Category = "HotUpdate|State")
	EHotUpdateState GetCurrentState() const { return CurrentState; }

	/// 获取当前版本
	UFUNCTION(BlueprintPure, Category = "HotUpdate|State")
	FHotUpdateVersionInfo GetCurrentVersion() const { return CurrentVersion; }

	/// 获取最新版本
	UFUNCTION(BlueprintPure, Category = "HotUpdate|State")
	FHotUpdateVersionInfo GetLatestVersion() const { return LatestVersion; }

	const FHotUpdateVersionCheckResult& GetVersionCheckResult() const { return VersionCheckResult; }

	/// 获取下载进度
	UFUNCTION(BlueprintPure, Category = "HotUpdate|State")
	FHotUpdateProgress GetDownloadProgress() const { return DownloadProgress; }

	UFUNCTION(BlueprintPure, Category="HotUpdate|State")
	FHotUpdateVersionInfo GetBaseVersion() const { return BaseVersion; }
	UFUNCTION(BlueprintPure, Category="HotUpdate|State")
	bool CanEnterGame() const;
	UFUNCTION(BlueprintPure, Category="HotUpdate|State")
	FString GetResourceStatus() const { return ResourceStatus; }
	UFUNCTION(BlueprintPure, Category="HotUpdate|State")
	FHotUpdateStageSnapshot GetStageSnapshot() const { return StageSnapshot; }
	DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FOnStageChanged, const FHotUpdateStageSnapshot&, Snapshot);
	UPROPERTY(BlueprintAssignable, Category="HotUpdate|Events")
	FOnStageChanged OnStageChanged;

	// == 事件委托 ==

	/// 状态改变事件
	DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FOnStateChanged, EHotUpdateState, NewState);
	UPROPERTY(BlueprintAssignable, Category = "HotUpdate|Events")
	FOnStateChanged OnStateChanged;

	/// 版本检查完成事件
	DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FOnVersionCheckComplete, const FHotUpdateVersionCheckResult&, Result);
	UPROPERTY(BlueprintAssignable, Category = "HotUpdate|Events")
	FOnVersionCheckComplete OnVersionCheckComplete;

	/// 下载进度更新事件
	DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FOnDownloadProgress, const FHotUpdateProgress&, Progress);
	UPROPERTY(BlueprintAssignable, Category = "HotUpdate|Events")
	FOnDownloadProgress OnDownloadProgress;

	/// 下载完成事件
	DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FOnDownloadComplete, bool, bSuccess);
	UPROPERTY(BlueprintAssignable, Category = "HotUpdate|Events")
	FOnDownloadComplete OnDownloadComplete;

	/// 更新应用完成事件
	DECLARE_DYNAMIC_MULTICAST_DELEGATE_TwoParams(FOnApplyComplete, bool, bSuccess, const FString&, ErrorMessage);
	UPROPERTY(BlueprintAssignable, Category = "HotUpdate|Events")
	FOnApplyComplete OnApplyComplete;

	/// 错误事件
	DECLARE_DYNAMIC_MULTICAST_DELEGATE_TwoParams(FOnError, EHotUpdateError, ErrorType, const FString&, ErrorMessage);
	UPROPERTY(BlueprintAssignable, Category = "HotUpdate|Events")
	FOnError OnError;

protected:
	/// 设置状态
	void SetState(EHotUpdateState NewState);

	/// 验证下载文件
	bool VerifyDownloadedFiles(FString& OutFailureReason);

	/// 清理旧版本
	void CleanupOldVersions(const FString& PreviousInstallId) const;

	/// 下载进度回调
	UFUNCTION()
	void HandleDownloadProgress(const FHotUpdateProgress& Progress);

	/// 下载完成回调
	UFUNCTION()
	void HandleDownloadComplete(bool bSuccess, const FString& ErrorMessage);
	void FailDownload(EHotUpdateError ErrorType, const FString& ErrorMessage);

private:
	// == 初始化与销毁子步骤（Initialize / Deinitialize 按顺序调用） ==

	bool InitializeSettings();
	void InitializeStorage(const UHotUpdateSettings& Settings);
	void ReadBasePackage();
	void SetStage(EHotUpdateStage Stage, const FString& Message, int64 Completed = 0, int64 Total = 0, bool bBusy = true);
	void ReportFallback(const FString& Error);
	void VerifyAsync(const FHotUpdateManifest& Manifest, const FString& Root, EHotUpdateStage Stage,
		TFunction<void(bool, const FString&)> Completion);
	void FinishApply(bool bVerified, const FString& Error);
	bool UnmountManifest(const FHotUpdateManifest& Manifest, const FString& Root);
	bool bLocalCheckRunning = false;
	bool bVerificationRunning = false;
	bool bResourcesReady = false;
	bool bBaseIdentityValid = false;
	bool bMinimalPackage = true;
	uint64 WorkGeneration = 0;
	FHotUpdateVersionInfo BaseVersion;
	TArray<FString> RequiredContainers;
	TMap<FString, TArray<FString>> RequiredContainerFiles;
	FString ResourceStatus;
	FString ActiveRoot;
	FString CandidateRoot;
	FString RepairRoot;
	FHotUpdateManifest ActiveManifest;
	FHotUpdateStageSnapshot StageSnapshot;
	void InitializeDownloader(const UHotUpdateSettings& Settings);
	void RestoreLocalPackages(int32 RecordIndex = 0);
	void ScheduleAutoCheck();
	void CancelAutoCheck();
	void StopActiveWork();

	/// 本地模式：从手动拷贝目录复制差异容器到本地 Pak 存储目录
	bool StartLocalCopy();

	/// 本地模式：定位并读取 latest.json / manifest.json，解析本地资源根目录
	bool ResolveLocalManifest(
		FString& OutManifestJson,
		FString& OutLocalSourceRoot,
		FString& OutLocalManifestDir,
		FString& OutErrorMessage) const;

	/// 计算增量下载列表（Container 级对比）
	void CalculateIncrementalDownload(
		const FHotUpdateManifest& ServerManifest,
		const FHotUpdateManifest& LocalManifest,
		FHotUpdateVersionCheckResult& OutResult);

	friend class FHotUpdateIncrementalDownloadTest;
	friend class FHotUpdateEntryGuardTest;

	// == Flow 控制 ==

	void StartFlow();
	void BuildFlow();

	/// 统一的 Flow 失败处理：设置状态、广播错误、广播版本检查结果、取消 Flow
	void FailFlowAndNotify(EHotUpdateError ErrorType, const FString& ErrorMessage, TSharedPtr<FControlFlowNode> FlowHandle);

	// == Flow 步骤回调 ==

	void StepFetchLatest(FControlFlowNodeRef FlowHandle);
	void StepFetchManifest(FControlFlowNodeRef FlowHandle);
	void StepProcessVersionCheck(FControlFlowNodeRef FlowHandle);
	void StepDownload(FControlFlowNodeRef FlowHandle);
	void StepApply(FControlFlowNodeRef FlowHandle);
	void OnFlowComplete();
	void OnFlowCancel();

	TSharedPtr<class IHttpRequest> VersionRequest;

	// == HTTP 回调 ==

	void OnLatestResponse(TSharedPtr<class IHttpRequest> Request, TSharedPtr<class IHttpResponse> Response, bool bSuccess);
	void OnManifestResponse(TSharedPtr<class IHttpRequest> Request, TSharedPtr<class IHttpResponse> Response, bool bSuccess);

	// == 成员 ==

	/// 当前状态
	UPROPERTY(Transient)
	EHotUpdateState CurrentState;

	/// 当前更新模式（来自配置，可被 SetUpdateMode 覆盖）
	EHotUpdateMode ActiveUpdateMode;

	/// 子系统是否已完成初始化（Deinitialize 后拒绝新的更新请求）
	bool bInitialized;

	/// 本地后台复制任务的取消标记
	TSharedPtr<std::atomic<bool>> LocalCopyCancelFlag;

	/// 当前版本
	UPROPERTY(Transient)
	FHotUpdateVersionInfo CurrentVersion;

	/// 最新版本
	UPROPERTY(Transient)
	FHotUpdateVersionInfo LatestVersion;

	/// 版本检查结果
	UPROPERTY(Transient)
	FHotUpdateVersionCheckResult VersionCheckResult;

	/// 下载进度
	UPROPERTY(Transient)
	FHotUpdateProgress DownloadProgress;

	/// 下载器实例
	UPROPERTY(Transient)
	TObjectPtr<UHotUpdateDownloaderBase> Downloader;

	/// Pak 管理器
	TUniquePtr<FHotUpdatePakManager> PakManager;

	/// 版本存储管理器
	TUniquePtr<FHotUpdateVersionStorage> VersionStorage;

	/// 自动检查更新的跨地图 Ticker 句柄（初始 Untitled 世界在 LoadMap 时销毁，不能挂在 World 定时器上）
	FTSTicker::FDelegateHandle AutoCheckTickerHandle;

	/// 缓存的服务器 Manifest（用于成功更新后保存到本地）
	FHotUpdateManifest CachedServerManifest;

	/// Flow 中间数据
	struct FFlowContext
	{
		TSharedPtr<FControlFlow> Flow;
		TSharedPtr<FControlFlowNode> LatestFlowHandle;
		TSharedPtr<FControlFlowNode> ManifestFlowHandle;
		TSharedPtr<FControlFlowNode> DownloadFlowHandle;
		TSharedPtr<FControlFlowNode> ApplyFlowHandle;
		FString LatestJsonResponse;
		FString ManifestUrl;
		FString ManifestJsonBody;
		FString LocalSourceRoot;
		FString LocalManifestDir;
		bool bVersionCheckHasUpdate = false;

		/// 重置所有中间状态
		void Reset()
		{
			Flow.Reset();
			LatestFlowHandle.Reset();
			ManifestFlowHandle.Reset();
			DownloadFlowHandle.Reset();
			ApplyFlowHandle.Reset();
			LatestJsonResponse.Empty();
			ManifestUrl.Empty();
			ManifestJsonBody.Empty();
			LocalSourceRoot.Empty();
			LocalManifestDir.Empty();
			bVersionCheckHasUpdate = false;
		}
	};

	FFlowContext FlowContext;
};
