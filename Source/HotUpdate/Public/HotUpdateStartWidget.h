// Copyright czm. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Blueprint/UserWidget.h"
#include "Core/HotUpdateTypes.h"
#include "HotUpdateStartWidget.generated.h"

class UButton;
class UProgressBar;
class UTextBlock;
class UHotUpdateManager;

/**
 * 轻量热更启动界面（纯 C++ 构建布局，不依赖任何 UMG 蓝图资产）
 *
 * 放行规则：
 * - 检查完成且无更新 -> 自动进入 TargetGameMap（可在设置关闭）
 * - 下载并 ApplyUpdate 成功 -> 自动进入 TargetGameMap（此时 Pak 已挂载）
 * - 失败/网络异常 -> 停留在启动页，可重试或手动点击进入游戏
 */
UCLASS()
class HOTUPDATE_API UHotUpdateStartWidget : public UUserWidget
{
	GENERATED_BODY()

public:
	virtual TSharedRef<SWidget> RebuildWidget() override;
	virtual void NativeConstruct() override;
	virtual void NativeDestruct() override;

	/// 立即打开 TargetGameMap（若未配置则只提示不跳转）
	UFUNCTION(BlueprintCallable, Category = "HotUpdate")
	void EnterTargetMap();

private:
	void BuildLayout();

	UFUNCTION()
	void HandleStateChanged(EHotUpdateState NewState);

	UFUNCTION()
	void HandleVersionCheckComplete(const FHotUpdateVersionCheckResult& Result);

	UFUNCTION()
	void HandleDownloadProgress(const FHotUpdateProgress& Progress);

	UFUNCTION()
	void HandleApplyComplete(bool bSuccess, const FString& ErrorMessage);

	UFUNCTION()
	void HandleError(EHotUpdateError ErrorType, const FString& ErrorMessage);

	UFUNCTION()
	void HandleRetryClicked();

	UFUNCTION()
	void HandleDownloadClicked();

	UFUNCTION()
	void HandleEnterClicked();

	void ScheduleEnterTargetMap();
	void SetStatus(const FString& Text);
	void UpdateVersionLabel();

private:
	UPROPERTY(Transient)
	TObjectPtr<UTextBlock> StatusText;

	UPROPERTY(Transient)
	TObjectPtr<UTextBlock> VersionText;

	UPROPERTY(Transient)
	TObjectPtr<UTextBlock> DetailText;

	UPROPERTY(Transient)
	TObjectPtr<UProgressBar> ProgressBar;

	UPROPERTY(Transient)
	TObjectPtr<UButton> RetryButton;

	UPROPERTY(Transient)
	TObjectPtr<UButton> DownloadButton;

	UPROPERTY(Transient)
	TObjectPtr<UButton> EnterButton;

	UPROPERTY(Transient)
	TObjectPtr<UHotUpdateManager> HotUpdateManager;

	FTimerHandle EnterTimerHandle;
	bool bButtonsBound = false;
	bool bEnterScheduled = false;
};
