// Copyright czm. All Rights Reserved.

#include "HotUpdateStartWidget.h"

#include "Blueprint/WidgetTree.h"
#include "Brushes/SlateRoundedBoxBrush.h"
#include "Components/Border.h"
#include "Components/Button.h"
#include "Components/ButtonSlot.h"
#include "Components/HorizontalBox.h"
#include "Components/HorizontalBoxSlot.h"
#include "Components/Overlay.h"
#include "Components/OverlaySlot.h"
#include "Components/ProgressBar.h"
#include "Components/SafeZone.h"
#include "Components/ScaleBox.h"
#include "Components/ScaleBoxSlot.h"
#include "Components/SizeBox.h"
#include "Components/TextBlock.h"
#include "Components/VerticalBox.h"
#include "Components/VerticalBoxSlot.h"
#include "Core/HotUpdateManager.h"
#include "Core/HotUpdateSettings.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "HotUpdate.h"
#include "Kismet/GameplayStatics.h"
#include "Styling/CoreStyle.h"
#include "TimerManager.h"

#define LOCTEXT_NAMESPACE "HotUpdateLauncher"

namespace
{
	const FLinearColor BackgroundColor = FColor(9, 16, 29);
	const FLinearColor PanelColor = FColor(17, 28, 47);
	const FLinearColor SidebarColor = FColor(24, 42, 67);
	const FLinearColor StatusBackground = FColor(12, 22, 39);
	const FLinearColor OutlineColor = FColor(48, 67, 94);
	const FLinearColor TextColor = FColor(239, 245, 255);
	const FLinearColor MutedColor = FColor(165, 185, 213);
	const FLinearColor AccentColor = FColor(130, 185, 255);
	const FLinearColor SuccessColor = FColor(113, 222, 184);
	const FLinearColor ErrorColor = FColor(255, 161, 164);

	UTextBlock* MakeText(UWidgetTree& Tree, const FText& Text, int32 Size, const FLinearColor& Color, bool bBold = false)
	{
		UTextBlock* Block = Tree.ConstructWidget<UTextBlock>();
		Block->SetText(Text);
		Block->SetFont(FCoreStyle::GetDefaultFontStyle(bBold ? TEXT("Bold") : TEXT("Regular"), Size));
		Block->SetColorAndOpacity(FSlateColor(Color));
		return Block;
	}

	UBorder* MakePanel(UWidgetTree& Tree, const FLinearColor& Color, float Radius, const FMargin& Padding, float OutlineWidth = 1.0f)
	{
		UBorder* Panel = Tree.ConstructWidget<UBorder>();
		Panel->SetBrush(FSlateRoundedBoxBrush(Color, Radius, OutlineColor, OutlineWidth));
		Panel->SetPadding(Padding);
		return Panel;
	}

	FButtonStyle ActionStyle(bool bPrimary)
	{
		FButtonStyle Style;
		Style.SetNormal(FSlateRoundedBoxBrush(bPrimary ? AccentColor : SidebarColor, 8.0f, OutlineColor, bPrimary ? 0.0f : 1.0f));
		Style.SetHovered(FSlateRoundedBoxBrush(bPrimary ? FLinearColor(FColor(173, 209, 255)) : FLinearColor(FColor(38, 59, 89)), 8.0f));
		Style.SetPressed(FSlateRoundedBoxBrush(bPrimary ? FLinearColor(FColor(105, 161, 234)) : StatusBackground, 8.0f));
		Style.SetNormalPadding(FMargin(0.0f));
		Style.SetPressedPadding(FMargin(0.0f));
		return Style;
	}

	UButton* MakeAction(UWidgetTree& Tree, UHorizontalBox& Row, UTextBlock& Label, bool bPrimary)
	{
		UButton* Button = Tree.ConstructWidget<UButton>();
		Button->SetStyle(ActionStyle(bPrimary));
		Button->SetCursor(EMouseCursor::Hand);

		UButtonSlot* LabelSlot = CastChecked<UButtonSlot>(Button->AddChild(&Label));
		LabelSlot->SetHorizontalAlignment(HAlign_Center);
		LabelSlot->SetVerticalAlignment(VAlign_Center);
		LabelSlot->SetPadding(FMargin(20.0f, 12.0f));

		UHorizontalBoxSlot* Slot = Row.AddChildToHorizontalBox(Button);
		Slot->SetPadding(FMargin(10.0f, 0.0f, 0.0f, 0.0f));
		return Button;
	}

	FText FormatSize(int64 Bytes)
	{
		return FText::AsMemory(static_cast<uint64>(FMath::Max<int64>(0, Bytes)));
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
	UWidgetTree& Tree = *WidgetTree;
	UBorder* Backdrop = MakePanel(Tree, BackgroundColor, 0.0f, FMargin(0.0f), 0.0f);
	Tree.RootWidget = Backdrop;

	USafeZone* SafeZone = Tree.ConstructWidget<USafeZone>();
	Backdrop->SetContent(SafeZone);
	// 在游戏视口的像素空间内缩放启动卡片，避免小编辑器视口的 DPI 曲线把正文缩得过小。
	UScaleBox* ViewportScale = Tree.ConstructWidget<UScaleBox>();
	ViewportScale->SetStretch(EStretch::UserSpecified);
	ViewportScale->SetIgnoreInheritedScale(true);
	SafeZone->AddChild(ViewportScale);
	UOverlay* Center = Tree.ConstructWidget<UOverlay>();
	UScaleBoxSlot* ViewportSlot = CastChecked<UScaleBoxSlot>(ViewportScale->AddChild(Center));
	ViewportSlot->SetHorizontalAlignment(HAlign_Fill);
	ViewportSlot->SetVerticalAlignment(VAlign_Fill);

	UScaleBox* Scale = Tree.ConstructWidget<UScaleBox>();
	Scale->SetStretch(EStretch::ScaleToFit);
	Scale->SetStretchDirection(EStretchDirection::DownOnly);
	UOverlaySlot* ScaleSlot = Center->AddChildToOverlay(Scale);
	ScaleSlot->SetHorizontalAlignment(HAlign_Fill);
	ScaleSlot->SetVerticalAlignment(VAlign_Fill);
	ScaleSlot->SetPadding(FMargin(24.0f, 18.0f));

	USizeBox* Frame = Tree.ConstructWidget<USizeBox>();
	Frame->SetWidthOverride(844.0f);
	UScaleBoxSlot* FrameSlot = CastChecked<UScaleBoxSlot>(Scale->AddChild(Frame));
	FrameSlot->SetHorizontalAlignment(HAlign_Center);
	FrameSlot->SetVerticalAlignment(VAlign_Center);

	UBorder* Card = MakePanel(Tree, PanelColor, 20.0f, FMargin(12.0f));
	Frame->AddChild(Card);
	UHorizontalBox* Columns = Tree.ConstructWidget<UHorizontalBox>();
	Card->SetContent(Columns);

	USizeBox* SidebarSize = Tree.ConstructWidget<USizeBox>();
	SidebarSize->SetWidthOverride(218.0f);
	Columns->AddChildToHorizontalBox(SidebarSize);
	UBorder* Sidebar = MakePanel(Tree, SidebarColor, 12.0f, FMargin(24.0f, 30.0f));
	SidebarSize->AddChild(Sidebar);
	UVerticalBox* Versions = Tree.ConstructWidget<UVerticalBox>();
	Sidebar->SetContent(Versions);

	Versions->AddChildToVerticalBox(MakeText(Tree, LOCTEXT("UpdateSource", "更新来源"), 13, MutedColor));
	ModeText = MakeText(Tree, FText::GetEmpty(), 22, AccentColor, true);
	Versions->AddChildToVerticalBox(ModeText)->SetPadding(FMargin(0.0f, 6.0f, 0.0f, 0.0f));

	USizeBox* Divider = Tree.ConstructWidget<USizeBox>();
	Divider->SetHeightOverride(1.0f);
	Divider->AddChild(MakePanel(Tree, OutlineColor, 0.0f, FMargin(0.0f), 0.0f));
	Versions->AddChildToVerticalBox(Divider)->SetPadding(FMargin(0.0f, 24.0f));

	Versions->AddChildToVerticalBox(MakeText(Tree, LOCTEXT("InstalledVersion", "已安装版本"), 13, MutedColor));
	CurrentVersionText = MakeText(Tree, FText::GetEmpty(), 18, TextColor, true);
	CurrentVersionText->SetAutoWrapText(true);
	Versions->AddChildToVerticalBox(CurrentVersionText)->SetPadding(FMargin(0.0f, 4.0f, 0.0f, 18.0f));
	Versions->AddChildToVerticalBox(MakeText(Tree, LOCTEXT("LatestVersion", "可用版本"), 13, MutedColor));
	LatestVersionText = MakeText(Tree, FText::GetEmpty(), 18, TextColor, true);
	LatestVersionText->SetAutoWrapText(true);
	Versions->AddChildToVerticalBox(LatestVersionText)->SetPadding(FMargin(0.0f, 4.0f, 0.0f, 0.0f));

	UVerticalBox* Main = Tree.ConstructWidget<UVerticalBox>();
	UHorizontalBoxSlot* MainSlot = Columns->AddChildToHorizontalBox(Main);
	MainSlot->SetSize(FSlateChildSize(ESlateSizeRule::Fill));
	MainSlot->SetPadding(FMargin(28.0f, 24.0f, 24.0f, 18.0f));
	Main->AddChildToVerticalBox(MakeText(Tree, LOCTEXT("Title", "游戏更新"), 32, TextColor, true));

	USizeBox* StatusSize = Tree.ConstructWidget<USizeBox>();
	StatusSize->SetMinDesiredHeight(142.0f);
	Main->AddChildToVerticalBox(StatusSize)->SetPadding(FMargin(0.0f, 22.0f, 0.0f, 24.0f));
	UBorder* Status = MakePanel(Tree, StatusBackground, 12.0f, FMargin(20.0f, 17.0f));
	StatusSize->AddChild(Status);
	UVerticalBox* StatusContent = Tree.ConstructWidget<UVerticalBox>();
	Status->SetContent(StatusContent);

	StatusText = MakeText(Tree, FText::GetEmpty(), 20, AccentColor, true);
	StatusContent->AddChildToVerticalBox(StatusText);
	DetailText = MakeText(Tree, FText::GetEmpty(), 14, MutedColor);
	DetailText->SetAutoWrapText(true);
	DetailText->SetWrappingPolicy(ETextWrappingPolicy::AllowPerCharacterWrapping);
	StatusContent->AddChildToVerticalBox(DetailText)->SetPadding(FMargin(0.0f, 8.0f, 0.0f, 0.0f));

	ProgressBar = Tree.ConstructWidget<UProgressBar>();
	FProgressBarStyle ProgressStyle;
	ProgressStyle.SetBackgroundImage(FSlateRoundedBoxBrush(SidebarColor, 4.0f));
	ProgressStyle.SetFillImage(FSlateRoundedBoxBrush(FLinearColor::White, 4.0f));
	ProgressStyle.SetMarqueeImage(FSlateRoundedBoxBrush(FLinearColor::White, 4.0f));
	ProgressBar->SetWidgetStyle(ProgressStyle);
	ProgressBar->SetFillColorAndOpacity(AccentColor);
	ProgressBar->SetBorderPadding(FVector2D::ZeroVector);

	USizeBox* ProgressSize = Tree.ConstructWidget<USizeBox>();
	ProgressSize->SetHeightOverride(8.0f);
	ProgressSize->AddChild(ProgressBar);
	StatusContent->AddChildToVerticalBox(ProgressSize)->SetPadding(FMargin(0.0f, 14.0f, 0.0f, 0.0f));

	UHorizontalBox* Actions = Tree.ConstructWidget<UHorizontalBox>();
	USizeBox* ActionsSize = Tree.ConstructWidget<USizeBox>();
	ActionsSize->SetMinDesiredHeight(44.0f);
	ActionsSize->AddChild(Actions);
	UVerticalBoxSlot* ActionsSlot = Main->AddChildToVerticalBox(ActionsSize);
	ActionsSlot->SetHorizontalAlignment(HAlign_Right);
	UTextBlock* EnterLabel = MakeText(Tree, LOCTEXT("EnterGame", "进入游戏"), 15, TextColor, true);
	EnterButton = MakeAction(Tree, *Actions, *EnterLabel, false);
	CheckButtonText = MakeText(Tree, LOCTEXT("CheckUpdates", "检查更新"), 15, BackgroundColor, true);
	RetryButton = MakeAction(Tree, *Actions, *CheckButtonText, true);
	DownloadButtonText = MakeText(Tree, FText::GetEmpty(), 15, BackgroundColor, true);
	DownloadButton = MakeAction(Tree, *Actions, *DownloadButtonText, true);
}

void UHotUpdateStartWidget::NativeConstruct()
{
	Super::NativeConstruct();
	if (!StatusText)
	{
		return;
	}

	RetryButton->OnClicked.AddUniqueDynamic(this, &UHotUpdateStartWidget::HandleRetryClicked);
	DownloadButton->OnClicked.AddUniqueDynamic(this, &UHotUpdateStartWidget::HandleDownloadClicked);
	EnterButton->OnClicked.AddUniqueDynamic(this, &UHotUpdateStartWidget::HandleEnterClicked);

	if (UGameInstance* GameInstance = GetGameInstance())
	{
		HotUpdateManager = GameInstance->GetSubsystem<UHotUpdateManager>();
	}
	if (!HotUpdateManager)
	{
		ShowStatus(LOCTEXT("Unavailable", "暂时无法检查更新"), LOCTEXT("UnavailableDetail", "热更服务未初始化。"), ErrorColor);
		ShowActions(nullptr, true);
		return;
	}

	HotUpdateManager->OnStateChanged.AddUniqueDynamic(this, &UHotUpdateStartWidget::HandleStateChanged);
	HotUpdateManager->OnDownloadProgress.AddUniqueDynamic(this, &UHotUpdateStartWidget::HandleDownloadProgress);
	HotUpdateManager->OnApplyComplete.AddUniqueDynamic(this, &UHotUpdateStartWidget::HandleApplyComplete);

	HandleStateChanged(HotUpdateManager->GetCurrentState());
}

void UHotUpdateStartWidget::NativeDestruct()
{
	if (UWorld* World = GetWorld())
	{
		World->GetTimerManager().ClearTimer(EnterTimerHandle);
	}
	if (HotUpdateManager)
	{
		HotUpdateManager->OnStateChanged.RemoveDynamic(this, &UHotUpdateStartWidget::HandleStateChanged);
		HotUpdateManager->OnDownloadProgress.RemoveDynamic(this, &UHotUpdateStartWidget::HandleDownloadProgress);
		HotUpdateManager->OnApplyComplete.RemoveDynamic(this, &UHotUpdateStartWidget::HandleApplyComplete);
		HotUpdateManager = nullptr;
	}
	if (RetryButton)
	{
		RetryButton->OnClicked.RemoveDynamic(this, &UHotUpdateStartWidget::HandleRetryClicked);
		DownloadButton->OnClicked.RemoveDynamic(this, &UHotUpdateStartWidget::HandleDownloadClicked);
		EnterButton->OnClicked.RemoveDynamic(this, &UHotUpdateStartWidget::HandleEnterClicked);
	}
	Super::NativeDestruct();
}

void UHotUpdateStartWidget::HandleStateChanged(EHotUpdateState NewState)
{
	UpdateVersionLabel();
	const bool bLocal = HotUpdateManager->GetUpdateMode() == EHotUpdateMode::Local;
	const UHotUpdateSettings& Settings = *UHotUpdateSettings::Get();
	const FHotUpdateVersionCheckResult& Result = HotUpdateManager->GetVersionCheckResult();

	switch (NewState)
	{
	case EHotUpdateState::Idle:
		if (Result.LatestVersion.bIsValid && !Result.bHasUpdate && Result.ErrorCode == EHotUpdateError::None)
		{
			ShowReady(LOCTEXT("UpToDate", "当前已是最新版本"));
		}
		else
		{
			ShowStatus(LOCTEXT("ReadyToCheck", "准备检查更新"), FText::GetEmpty(), AccentColor);
			CheckButtonText->SetText(LOCTEXT("CheckUpdates", "检查更新"));
			ShowActions(RetryButton, !Settings.bAutoCheckOnStartup);
		}
		break;
	case EHotUpdateState::CheckingVersion:
		ShowStatus(bLocal ? LOCTEXT("CheckingLocal", "正在检查本地更新") : LOCTEXT("CheckingOnline", "正在检查服务器版本"),
			FText::GetEmpty(), AccentColor, true);
		ProgressBar->SetIsMarquee(true);
		ShowActions(nullptr, false);
		break;
	case EHotUpdateState::UpdateAvailable:
		ShowStatus(LOCTEXT("NewVersion", "发现可用更新"), FText::Format(LOCTEXT("UpdateSize", "{0} 个补丁包 · {1}"),
			FText::AsNumber(Result.UpdateContainers.Num()), FormatSize(Result.IncrementalDownloadSize)), AccentColor);
		DownloadButtonText->SetText(bLocal ? LOCTEXT("InstallLocal", "安装本地更新") : LOCTEXT("DownloadUpdate", "下载更新"));
		ShowActions(Settings.bAutoDownload ? nullptr : DownloadButton, !Settings.bAutoDownload);
		break;
	case EHotUpdateState::Downloading:
	case EHotUpdateState::Paused:
		ShowStatus(NewState == EHotUpdateState::Paused ? LOCTEXT("Paused", "下载已暂停") :
			(bLocal ? LOCTEXT("Copying", "正在复制补丁") : LOCTEXT("Downloading", "正在下载补丁")), FText::GetEmpty(), AccentColor, true);
		ShowActions(nullptr, false);
		HandleDownloadProgress(HotUpdateManager->GetDownloadProgress());
		break;
	case EHotUpdateState::Downloaded:
	case EHotUpdateState::Installing:
		ShowStatus(LOCTEXT("Installing", "正在安装更新"), LOCTEXT("InstallingDetail", "正在校验并挂载补丁内容。"), AccentColor);
		ShowActions(nullptr, false);
		break;
	case EHotUpdateState::Success:
		ShowReady(LOCTEXT("Installed", "更新已安装"));
		break;
	case EHotUpdateState::Failed:
		ShowError(Result.ErrorCode, Result.ErrorMessage);
		break;
	}
}

void UHotUpdateStartWidget::HandleDownloadProgress(const FHotUpdateProgress& Progress)
{
	if (Progress.TotalBytes <= 0)
	{
		ProgressBar->SetIsMarquee(HotUpdateManager->GetCurrentState() == EHotUpdateState::Downloading);
		return;
	}

	const float Fraction = FMath::Clamp(static_cast<float>(Progress.DownloadedBytes) / Progress.TotalBytes, 0.0f, 1.0f);
	ProgressBar->SetIsMarquee(false);
	ProgressBar->SetPercent(Fraction);
	FText ProgressText = FText::Format(LOCTEXT("Progress", "{0} · {1} / {2}"),
		FText::AsPercent(Fraction), FormatSize(Progress.DownloadedBytes), FormatSize(Progress.TotalBytes));
	if (Progress.DownloadSpeed >= 1.0f && HotUpdateManager->GetCurrentState() == EHotUpdateState::Downloading)
	{
		ProgressText = FText::Format(LOCTEXT("ProgressRate", "{0} · {1}/s"), ProgressText, FormatSize(static_cast<int64>(Progress.DownloadSpeed)));
	}
	DetailText->SetText(ProgressText);
}

void UHotUpdateStartWidget::HandleApplyComplete(bool bSuccess, const FString& ErrorMessage)
{
	if (!bSuccess)
	{
		ShowStatus(LOCTEXT("InstallFailed", "更新安装失败"), FText::FromString(ErrorMessage), ErrorColor);
	}
}

void UHotUpdateStartWidget::ShowError(EHotUpdateError ErrorType, const FString& ErrorMessage)
{
	FText Title = LOCTEXT("Error", "更新未完成");
	FText Detail = FText::FromString(ErrorMessage);
	switch (ErrorType)
	{
	case EHotUpdateError::NetworkError:
		Title = LOCTEXT("NetworkError", "无法获取更新信息");
		Detail = LOCTEXT("NetworkErrorDetail", "请检查更新地址、网络和服务器状态，然后重新检查。");
		break;
	case EHotUpdateError::EmptyUrl:
	case EHotUpdateError::InvalidUrl:
		Title = LOCTEXT("ServerConfigError", "更新地址未正确配置");
		Detail = LOCTEXT("ServerConfigErrorDetail", "请检查 HotUpdate.ini 中的联机更新地址。");
		break;
	case EHotUpdateError::LocalSourceError:
		Title = LOCTEXT("LocalError", "无法读取本地补丁");
		Detail = LOCTEXT("LocalErrorDetail", "请检查本地源目录、版本清单及清单中列出的补丁文件。");
		break;
	case EHotUpdateError::ParseError:
	case EHotUpdateError::InvalidVersion:
		Title = LOCTEXT("ManifestError", "无法读取版本信息");
		Detail = LOCTEXT("ManifestErrorDetail", "请检查版本入口和补丁清单的内容是否有效。");
		break;
	case EHotUpdateError::DownloadFailed:
		Title = LOCTEXT("TransferError", "补丁传输失败");
		break;
	default:
		break;
	}

	ShowStatus(Title, Detail, ErrorColor);
	if (!ErrorMessage.IsEmpty())
	{
		StatusText->SetToolTipText(FText::FromString(ErrorMessage));
	}
	CheckButtonText->SetText(LOCTEXT("CheckAgain", "重新检查"));
	ShowActions(RetryButton, true);
}

void UHotUpdateStartWidget::HandleRetryClicked()
{
	if (HotUpdateManager && (HotUpdateManager->GetCurrentState() == EHotUpdateState::Idle ||
		HotUpdateManager->GetCurrentState() == EHotUpdateState::Failed))
	{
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

void UHotUpdateStartWidget::ShowReady(const FText& Title)
{
	const bool bCanEnter = !UHotUpdateSettings::Get()->TargetGameMap.IsEmpty();
	const bool bAutoEntering = ScheduleEnterTargetMap();
	const FText Detail = bCanEnter
		? (bAutoEntering ? LOCTEXT("AutoEntering", "正在进入游戏…") : LOCTEXT("ReadyToEnter", "可以进入游戏。"))
		: LOCTEXT("MissingTarget", "请在 HotUpdate.ini 中设置 TargetGameMap。");
	ShowStatus(Title, Detail, SuccessColor);
	ShowActions(bCanEnter ? EnterButton.Get() : nullptr, bCanEnter);
}

bool UHotUpdateStartWidget::ScheduleEnterTargetMap()
{
	const UHotUpdateSettings& Settings = *UHotUpdateSettings::Get();
	UWorld* World = GetWorld();
	if (!World || !Settings.bAutoEnterTargetMap || Settings.TargetGameMap.IsEmpty())
	{
		return false;
	}

	FTimerManager& Timers = World->GetTimerManager();
	if (!Timers.IsTimerActive(EnterTimerHandle))
	{
		// 在检查或安装的回调结束后再切图。
		Timers.SetTimer(EnterTimerHandle, this, &UHotUpdateStartWidget::EnterTargetMap, 0.35f, false);
	}
	return true;
}

void UHotUpdateStartWidget::EnterTargetMap()
{
	const FString& TargetMap = UHotUpdateSettings::Get()->TargetGameMap;
	if (TargetMap.IsEmpty())
	{
		if (StatusText)
		{
			ShowStatus(LOCTEXT("MissingMap", "未配置主地图"), LOCTEXT("MissingTarget", "请在 HotUpdate.ini 中设置 TargetGameMap。"), ErrorColor);
		}
		return;
	}

	if (UWorld* World = GetWorld())
	{
		World->GetTimerManager().ClearTimer(EnterTimerHandle);
	}
	RemoveFromParent();

	// 启动页使用 UIOnly，切图前恢复游戏输入。
	if (APlayerController* PC = GetOwningPlayer())
	{
		PC->SetInputMode(FInputModeGameOnly().SetConsumeCaptureMouseDown(false));
	}

	UE_LOG(LogHotUpdate, Log, TEXT("HotUpdateStartWidget: opening target game map %s"), *TargetMap);
	UGameplayStatics::OpenLevel(this, FName(*TargetMap), true);
}

void UHotUpdateStartWidget::ShowStatus(const FText& Title, const FText& Detail, const FLinearColor& Color, bool bShowProgress)
{
	StatusText->SetText(Title);
	StatusText->SetToolTipText(FText::GetEmpty());
	StatusText->SetColorAndOpacity(FSlateColor(Color));
	DetailText->SetText(Detail);
	ProgressBar->SetIsMarquee(false);
	ProgressBar->SetPercent(0.0f);
	ProgressBar->GetParent()->SetVisibility(bShowProgress ? ESlateVisibility::HitTestInvisible : ESlateVisibility::Collapsed);
}

void UHotUpdateStartWidget::ShowActions(UButton* Primary, bool bCanEnter)
{
	RetryButton->SetVisibility(Primary == RetryButton.Get() ? ESlateVisibility::Visible : ESlateVisibility::Collapsed);
	DownloadButton->SetVisibility(Primary == DownloadButton.Get() ? ESlateVisibility::Visible : ESlateVisibility::Collapsed);
	EnterButton->SetVisibility(bCanEnter ? ESlateVisibility::Visible : ESlateVisibility::Collapsed);
	if (bCanEnter)
	{
		const bool bEnterIsPrimary = Primary == EnterButton.Get();
		EnterButton->SetStyle(ActionStyle(bEnterIsPrimary));
		CastChecked<UTextBlock>(EnterButton->GetContent())->SetColorAndOpacity(
			FSlateColor(bEnterIsPrimary ? BackgroundColor : TextColor));
	}

	UButton* FocusedAction = Primary ? Primary : (bCanEnter ? EnterButton.Get() : nullptr);
	if (FocusedAction && GetOwningPlayer())
	{
		FocusedAction->SetUserFocus(GetOwningPlayer());
	}
}

void UHotUpdateStartWidget::UpdateVersionLabel()
{
	const FHotUpdateVersionInfo Current = HotUpdateManager->GetCurrentVersion();
	const FHotUpdateVersionInfo& Latest = HotUpdateManager->GetVersionCheckResult().LatestVersion;
	CurrentVersionText->SetText(Current.bIsValid ? FText::FromString(Current.ToString()) : LOCTEXT("BaseVersion", "基础版本"));
	LatestVersionText->SetText(Latest.bIsValid ? FText::FromString(Latest.ToString()) : LOCTEXT("UnknownVersion", "—"));
	ModeText->SetText(HotUpdateManager->GetUpdateMode() == EHotUpdateMode::Local ? LOCTEXT("LocalMode", "本地补丁") : LOCTEXT("OnlineMode", "联机更新"));
}

#undef LOCTEXT_NAMESPACE
