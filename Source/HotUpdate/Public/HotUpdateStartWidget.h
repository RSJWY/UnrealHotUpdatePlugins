// Copyright czm. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Blueprint/UserWidget.h"
#include "Core/HotUpdateTypes.h"
#include "HotUpdateStartWidget.generated.h"

class UButton;
class UProgressBar;
class UScrollBox;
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
	friend class FHotUpdateLauncherErrorTest;
	friend class FHotUpdateEntryGuardTest;

	void BuildLayout();

	UFUNCTION()
	void HandleStateChanged(EHotUpdateState NewState);
	UFUNCTION()
	void HandleStageChanged(const FHotUpdateStageSnapshot& Snapshot);

	UFUNCTION()
	void HandleDownloadProgress(const FHotUpdateProgress& Progress);

	UFUNCTION()
	void HandleCopyClicked();

	UFUNCTION()
	void HandleRetryClicked();

	UFUNCTION()
	void HandleDownloadClicked();

	UFUNCTION()
	void HandleEnterClicked();

	bool ScheduleEnterTargetMap();
	void ShowReady(const FText& Title);
	void ShowError(EHotUpdateError ErrorType, const FString& ErrorMessage);
	void ShowStatus(const FText& Title, const FText& Detail, const FLinearColor& Color, bool bShowProgress = false);
	void ShowActions(UButton* Primary, bool bCanEnter);
	void UpdateVersionLabel();

private:
	UPROPERTY(Transient)
	TObjectPtr<UTextBlock> StatusText;

	UPROPERTY(Transient)
	TObjectPtr<UTextBlock> CurrentVersionText;
	UPROPERTY(Transient)
	TObjectPtr<UTextBlock> BaseVersionText;

	UPROPERTY(Transient)
	TObjectPtr<UTextBlock> LatestVersionText;

	UPROPERTY(Transient)
	TObjectPtr<UTextBlock> ModeText;

	UPROPERTY(Transient)
	TObjectPtr<UTextBlock> DetailText;

	UPROPERTY(Transient)
	TObjectPtr<UScrollBox> DetailsScroll;

	UPROPERTY(Transient)
	TObjectPtr<UTextBlock> ErrorText;

	UPROPERTY(Transient)
	TObjectPtr<UTextBlock> SourceText;

	UPROPERTY(Transient)
	TObjectPtr<UTextBlock> ChangesText;

	UPROPERTY(Transient)
	TObjectPtr<UButton> CopyButton;

	UPROPERTY(Transient)
	TObjectPtr<UTextBlock> CopyButtonText;

	UPROPERTY(Transient)
	TObjectPtr<UProgressBar> ProgressBar;

	UPROPERTY(Transient)
	TObjectPtr<UTextBlock> CheckButtonText;

	UPROPERTY(Transient)
	TObjectPtr<UTextBlock> DownloadButtonText;

	UPROPERTY(Transient)
	TObjectPtr<UButton> RetryButton;

	UPROPERTY(Transient)
	TObjectPtr<UButton> DownloadButton;

	UPROPERTY(Transient)
	TObjectPtr<UButton> EnterButton;

	UPROPERTY(Transient)
	TObjectPtr<UHotUpdateManager> HotUpdateManager;

	FTimerHandle EnterTimerHandle;
};
