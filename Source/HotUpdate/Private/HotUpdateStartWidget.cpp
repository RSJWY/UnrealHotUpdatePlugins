// Copyright czm. All Rights Reserved.

#include "HotUpdateStartWidget.h"
#include "Core/HotUpdateManager.h"
#include "Core/HotUpdateSettings.h"
#include "HotUpdate.h"
#include "Blueprint/WidgetTree.h"
#include "Components/Border.h"
#include "Components/Button.h"
#include "Components/HorizontalBox.h"
#include "Components/HorizontalBoxSlot.h"
#include "Components/Overlay.h"
#include "Components/OverlaySlot.h"
#include "Components/ProgressBar.h"
#include "Components/SizeBox.h"
#include "Components/Spacer.h"
#include "Components/TextBlock.h"
#include "Components/VerticalBox.h"
#include "Components/VerticalBoxSlot.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "Kismet/GameplayStatics.h"
#include "Styling/CoreStyle.h"
#include "TimerManager.h"

namespace
{
	UTextBlock* MakeText(UWidgetTree* Tree, UWidget* Parent, const FString& Text, int32 FontSize, const FLinearColor& Color)
	{
		UTextBlock* Block = Tree->ConstructWidget<UTextBlock>(UTextBlock::StaticClass());
		Block->SetText(FText::FromString(Text));
		Block->SetFont(FCoreStyle::GetDefaultFontStyle("Regular", FontSize));
		Block->SetColorAndOpacity(FSlateColor(Color));
		Block->SetAutoWrapText(true);
		if (UVerticalBox* Box = Cast<UVerticalBox>(Parent))
		{
			UVerticalBoxSlot* Slot = Box->AddChildToVerticalBox(Block);
			Slot->SetPadding(FMargin(0.0f, 4.0f));
			Slot->SetHorizontalAlignment(HAlign_Fill);
		}
		return Block;
	}

	UButton* MakeButton(UWidgetTree* Tree, UHorizontalBox* Box, const FString& Label)
	{
		UButton* Button = Tree->ConstructWidget<UButton>(UButton::StaticClass());
		UTextBlock* LabelText = Tree->ConstructWidget<UTextBlock>(UTextBlock::StaticClass());
		LabelText->SetText(FText::FromString(Label));
		LabelText->SetJustification(ETextJustify::Center);
		LabelText->SetColorAndOpacity(FSlateColor(FLinearColor::White));
		Button->AddChild(LabelText);

		UHorizontalBoxSlot* Slot = Box->AddChildToHorizontalBox(Button);
		Slot->SetSize(FSlateChildSize(ESlateSizeRule::Fill));
		Slot->SetPadding(FMargin(4.0f, 0.0f));
		return Button;
	}
}

TSharedRef<SWidget> UHotUpdateStartWidget::RebuildWidget()
{
	if (!WidgetTree->RootWidget)
	{
		BuildLayout();
	}
	return Super::RebuildWidget();
}

void UHotUpdateStartWidget::BuildLayout()
{
	UOverlay* RootOverlay = WidgetTree->ConstructWidget<UOverlay>(UOverlay::StaticClass(), TEXT("RootOverlay"));
	WidgetTree->RootWidget = RootOverlay;

	UBorder* Background = WidgetTree->ConstructWidget<UBorder>(UBorder::StaticClass(), TEXT("Background"));
	Background->SetBrushColor(FLinearColor(0.018f, 0.022f, 0.035f, 1.0f));
	Background->SetPadding(FMargin(0.0f));
	if (UOverlaySlot* BackgroundSlot = RootOverlay->AddChildToOverlay(Background))
	{
		BackgroundSlot->SetHorizontalAlignment(HAlign_Fill);
		BackgroundSlot->SetVerticalAlignment(VAlign_Fill);
	}

	UOverlay* CenterOverlay = WidgetTree->ConstructWidget<UOverlay>(UOverlay::StaticClass());
	Background->SetContent(CenterOverlay);

	USizeBox* CardSize = WidgetTree->ConstructWidget<USizeBox>(USizeBox::StaticClass());
	CardSize->SetWidthOverride(620.0f);
	CardSize->SetHeightOverride(360.0f);
	if (UOverlaySlot* CardSlot = CenterOverlay->AddChildToOverlay(CardSize))
	{
		CardSlot->SetHorizontalAlignment(HAlign_Center);
		CardSlot->SetVerticalAlignment(VAlign_Center);
	}

	UBorder* Card = WidgetTree->ConstructWidget<UBorder>(UBorder::StaticClass(), TEXT("Card"));
	Card->SetBrushColor(FLinearColor(0.055f, 0.07f, 0.11f, 1.0f));
	Card->SetPadding(FMargin(28.0f, 24.0f));
	CardSize->AddChild(Card);

	UVerticalBox* VBox = WidgetTree->ConstructWidget<UVerticalBox>(UVerticalBox::StaticClass());
	Card->SetContent(VBox);

	MakeText(WidgetTree, VBox, TEXT("热更新 / Hot Update"), 24, FLinearColor::White);
	VersionText = MakeText(WidgetTree, VBox, TEXT("Local Version: -"), 13, FLinearColor(0.65f, 0.7f, 0.78f));

	USpacer* Spacer = WidgetTree->ConstructWidget<USpacer>(USpacer::StaticClass());
	Spacer->SetSize(FVector2D(1.0f, 14.0f));
	VBox->AddChildToVerticalBox(Spacer);

	StatusText = MakeText(WidgetTree, VBox, TEXT("准备检查更新..."), 16, FLinearColor(0.85f, 0.92f, 1.0f));

	ProgressBar = WidgetTree->ConstructWidget<UProgressBar>(UProgressBar::StaticClass(), TEXT("ProgressBar"));
	ProgressBar->SetPercent(0.0f);
	ProgressBar->SetFillColorAndOpacity(FLinearColor(0.2f, 0.65f, 1.0f, 1.0f));
	if (UVerticalBoxSlot* ProgressSlot = VBox->AddChildToVerticalBox(ProgressBar))
	{
		ProgressSlot->SetPadding(FMargin(0.0f, 10.0f, 0.0f, 4.0f));
		ProgressSlot->SetHorizontalAlignment(HAlign_Fill);
	}

	DetailText = MakeText(WidgetTree, VBox, TEXT(""), 12, FLinearColor(0.62f, 0.68f, 0.76f));

	UVerticalBoxSlot* ButtonRowSlot = VBox->AddChildToVerticalBox(WidgetTree->ConstructWidget<UHorizontalBox>(UHorizontalBox::StaticClass(), TEXT("ButtonRow")));
	ButtonRowSlot->SetPadding(FMargin(0.0f, 22.0f, 0.0f, 0.0f));
	ButtonRowSlot->SetVerticalAlignment(VAlign_Bottom);
	UHorizontalBox* ButtonRow = Cast<UHorizontalBox>(ButtonRowSlot->GetContent());

	RetryButton = MakeButton(WidgetTree, ButtonRow, TEXT("重新检查"));
	const UHotUpdateSettings* Settings = UHotUpdateSettings::Get();
	DownloadButton = MakeButton(WidgetTree, ButtonRow,
		(Settings && Settings->UpdateMode == EHotUpdateMode::Local) ? TEXT("安装本地更新") : TEXT("下载更新"));
	EnterButton = MakeButton(WidgetTree, ButtonRow, TEXT("进入游戏"));
	DownloadButton->SetVisibility(ESlateVisibility::Collapsed);
}

void UHotUpdateStartWidget::NativeConstruct()
{
	Super::NativeConstruct();

	if (UGameInstance* GameInstance = UGameplayStatics::GetGameInstance(this))
	{
		HotUpdateManager = GameInstance->GetSubsystem<UHotUpdateManager>();
	}
	if (!HotUpdateManager)
	{
		SetStatus(TEXT("HotUpdateManager not found"));
		return;
	}

	HotUpdateManager->OnStateChanged.AddDynamic(this, &UHotUpdateStartWidget::HandleStateChanged);
	HotUpdateManager->OnVersionCheckComplete.AddDynamic(this, &UHotUpdateStartWidget::HandleVersionCheckComplete);
	HotUpdateManager->OnDownloadProgress.AddDynamic(this, &UHotUpdateStartWidget::HandleDownloadProgress);
	HotUpdateManager->OnApplyComplete.AddDynamic(this, &UHotUpdateStartWidget::HandleApplyComplete);
	HotUpdateManager->OnError.AddDynamic(this, &UHotUpdateStartWidget::HandleError);

	if (!bButtonsBound)
	{
		RetryButton->OnClicked.AddDynamic(this, &UHotUpdateStartWidget::HandleRetryClicked);
		DownloadButton->OnClicked.AddDynamic(this, &UHotUpdateStartWidget::HandleDownloadClicked);
		EnterButton->OnClicked.AddDynamic(this, &UHotUpdateStartWidget::HandleEnterClicked);
		bButtonsBound = true;
	}

	UpdateVersionLabel();
	HandleStateChanged(HotUpdateManager->GetCurrentState());

	// 若用户关闭了启动时自动检查，则由启动界面主动发起一次检查
	const UHotUpdateSettings* Settings = UHotUpdateSettings::Get();
	if (Settings && !Settings->bAutoCheckOnStartup && HotUpdateManager->GetCurrentState() == EHotUpdateState::Idle)
	{
		HotUpdateManager->CheckForUpdate();
	}
}

void UHotUpdateStartWidget::NativeDestruct()
{
	if (GetWorld())
	{
		GetWorld()->GetTimerManager().ClearTimer(EnterTimerHandle);
	}

	if (HotUpdateManager)
	{
		HotUpdateManager->OnStateChanged.RemoveDynamic(this, &UHotUpdateStartWidget::HandleStateChanged);
		HotUpdateManager->OnVersionCheckComplete.RemoveDynamic(this, &UHotUpdateStartWidget::HandleVersionCheckComplete);
		HotUpdateManager->OnDownloadProgress.RemoveDynamic(this, &UHotUpdateStartWidget::HandleDownloadProgress);
		HotUpdateManager->OnApplyComplete.RemoveDynamic(this, &UHotUpdateStartWidget::HandleApplyComplete);
		HotUpdateManager->OnError.RemoveDynamic(this, &UHotUpdateStartWidget::HandleError);
	}

	if (RetryButton) RetryButton->OnClicked.RemoveDynamic(this, &UHotUpdateStartWidget::HandleRetryClicked);
	if (DownloadButton) DownloadButton->OnClicked.RemoveDynamic(this, &UHotUpdateStartWidget::HandleDownloadClicked);
	if (EnterButton) EnterButton->OnClicked.RemoveDynamic(this, &UHotUpdateStartWidget::HandleEnterClicked);
	bButtonsBound = false;

	Super::NativeDestruct();
}

void UHotUpdateStartWidget::HandleStateChanged(EHotUpdateState NewState)
{
	const bool bLocalMode = HotUpdateManager && HotUpdateManager->GetUpdateMode() == EHotUpdateMode::Local;

	if (DownloadButton)
	{
		DownloadButton->SetVisibility(NewState == EHotUpdateState::UpdateAvailable ? ESlateVisibility::Visible : ESlateVisibility::Collapsed);
	}

	switch (NewState)
	{
	case EHotUpdateState::Idle:
		break;
	case EHotUpdateState::CheckingVersion:
		SetStatus(bLocalMode ? TEXT("正在检查本地热更资源...") : TEXT("正在检查最新版本..."));
		break;
	case EHotUpdateState::UpdateAvailable:
		SetStatus(bLocalMode ? TEXT("检测到本地热更资源，准备安装") : TEXT("检测到新版本，准备下载"));
		break;
	case EHotUpdateState::Downloading:
		SetStatus(bLocalMode ? TEXT("正在拷贝本地热更包...") : TEXT("正在下载热更包..."));
		break;
	case EHotUpdateState::Paused:
		SetStatus(TEXT("下载已暂停"));
		break;
	case EHotUpdateState::Downloaded:
		SetStatus(TEXT("下载完成，准备安装"));
		break;
	case EHotUpdateState::Installing:
		SetStatus(TEXT("正在校验并挂载热更包..."));
		break;
	case EHotUpdateState::Success:
		SetStatus(TEXT("热更新完成，正在进入游戏..."));
		break;
	case EHotUpdateState::Failed:
		break;
	}
}

void UHotUpdateStartWidget::HandleVersionCheckComplete(const FHotUpdateVersionCheckResult& Result)
{
	UpdateVersionLabel();
	if (Result.ErrorCode != EHotUpdateError::None)
	{
		return;
	}

	if (!Result.bHasUpdate)
	{
		ProgressBar->SetPercent(1.0f);
		SetStatus(TEXT("当前已是最新版本，正在进入游戏..."));
		ScheduleEnterTargetMap();
	}
	else
	{
		const bool bLocalMode = HotUpdateManager && HotUpdateManager->GetUpdateMode() == EHotUpdateMode::Local;
		if (bLocalMode)
		{
			SetStatus(FString::Printf(TEXT("发现本地热更版本 %s，准备拷贝热更内容"), *Result.LatestVersion.ToString()));
			DetailText->SetText(FText::FromString(FString::Printf(TEXT("待复制容器: %d 个，共 %.2f MB"),
				Result.UpdateContainers.Num(), Result.IncrementalDownloadSize / (1024.0 * 1024.0))));
		}
		else
		{
			SetStatus(FString::Printf(TEXT("发现新版本 %s，准备下载热更内容"), *Result.LatestVersion.ToString()));
			DetailText->SetText(FText::FromString(FString::Printf(TEXT("待下载容器: %d 个，预计 %.2f MB"),
				Result.UpdateContainers.Num(), Result.IncrementalDownloadSize / (1024.0 * 1024.0))));
		}
	}
}

void UHotUpdateStartWidget::HandleDownloadProgress(const FHotUpdateProgress& Progress)
{
	const float Percent = Progress.TotalBytes > 0 ? static_cast<float>(Progress.DownloadedBytes) / static_cast<float>(Progress.TotalBytes) : 0.0f;
	ProgressBar->SetPercent(Percent);
	DetailText->SetText(FText::FromString(FString::Printf(TEXT("%.2f / %.2f MB   |   %.2f MB/s   |   %d%%"),
		Progress.DownloadedBytes / (1024.0 * 1024.0),
		Progress.TotalBytes / (1024.0 * 1024.0),
		Progress.DownloadSpeed / (1024.0 * 1024.0),
		FMath::RoundToInt(Percent * 100.0f))));
}

void UHotUpdateStartWidget::HandleApplyComplete(bool bSuccess, const FString& ErrorMessage)
{
	if (bSuccess)
	{
		ProgressBar->SetPercent(1.0f);
		DetailText->SetText(FText::GetEmpty());
		SetStatus(TEXT("热更新已挂载生效，正在进入游戏..."));
		ScheduleEnterTargetMap();
	}
	else
	{
		SetStatus(TEXT("更新安装失败：") + ErrorMessage);
	}
}

void UHotUpdateStartWidget::HandleError(EHotUpdateError ErrorType, const FString& ErrorMessage)
{
	// 失败时不自动放行，避免网络异常时误以为已完成最新热更；玩家可重试或手动进入
	ProgressBar->SetPercent(0.0f);
	DetailText->SetText(FText::GetEmpty());
	SetStatus(TEXT("热更新未完成：") + ErrorMessage + TEXT("（可点击“重新检查”或“进入游戏”）"));
}

void UHotUpdateStartWidget::HandleRetryClicked()
{
	if (HotUpdateManager)
	{
		ProgressBar->SetPercent(0.0f);
		DetailText->SetText(FText::GetEmpty());
		HotUpdateManager->CheckForUpdate();
	}
}

void UHotUpdateStartWidget::HandleDownloadClicked()
{
	if (HotUpdateManager && HotUpdateManager->GetCurrentState() == EHotUpdateState::UpdateAvailable)
	{
		HotUpdateManager->StartDownload();
	}
}

void UHotUpdateStartWidget::HandleEnterClicked()
{
	EnterTargetMap();
}

void UHotUpdateStartWidget::ScheduleEnterTargetMap()
{
	const UHotUpdateSettings* Settings = UHotUpdateSettings::Get();
	if (!Settings || !Settings->bAutoEnterTargetMap || Settings->TargetGameMap.IsEmpty() || bEnterScheduled)
	{
		if (Settings && Settings->TargetGameMap.IsEmpty())
		{
			UE_LOG(LogHotUpdate, Warning, TEXT("TargetGameMap is empty, staying on hot update start map"));
		}
		return;
	}

	bEnterScheduled = true;
	if (UWorld* World = GetWorld())
	{
		// 留出 0.2 秒让当前热更 Flow 正常收尾，再发起地图切换
		World->GetTimerManager().SetTimer(EnterTimerHandle, this, &UHotUpdateStartWidget::EnterTargetMap, 0.2f, false);
	}
}

void UHotUpdateStartWidget::EnterTargetMap()
{
	const UHotUpdateSettings* Settings = UHotUpdateSettings::Get();
	if (!Settings || Settings->TargetGameMap.IsEmpty())
	{
		UE_LOG(LogHotUpdate, Warning, TEXT("HotUpdateStartWidget: TargetGameMap is not configured"));
		SetStatus(TEXT("未配置 TargetGameMap（请在 Hot Update Settings 中设置主地图路径）"));
		return;
	}

	// 启动界面挂在 GameViewport 上，切图不会自动销毁；不主动移除会盖住新场景并拦截输入
	if (GetWorld())
	{
		GetWorld()->GetTimerManager().ClearTimer(EnterTimerHandle);
	}
	RemoveFromParent();

	// UIOnly 会让 GameViewport 忽略游戏输入，移除界面和切图都不会恢复它。
	if (APlayerController* PC = GetOwningPlayer())
	{
		PC->SetInputMode(FInputModeGameOnly().SetConsumeCaptureMouseDown(false));
	}

	UE_LOG(LogHotUpdate, Log, TEXT("HotUpdateStartWidget: opening target game map %s"), *Settings->TargetGameMap);
	UGameplayStatics::OpenLevel(this, FName(*Settings->TargetGameMap), true);
}

void UHotUpdateStartWidget::SetStatus(const FString& Text)
{
	if (StatusText)
	{
		StatusText->SetText(FText::FromString(Text));
	}
}

void UHotUpdateStartWidget::UpdateVersionLabel()
{
	if (HotUpdateManager && VersionText)
	{
		VersionText->SetText(FText::FromString(FString::Printf(TEXT("本地版本: %s   服务器版本: %s"),
			*HotUpdateManager->GetCurrentVersion().ToString(), *HotUpdateManager->GetLatestVersion().ToString())));
	}
}
