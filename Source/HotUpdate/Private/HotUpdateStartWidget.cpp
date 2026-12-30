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
#include "Components/ScrollBox.h"
#include "Components/SizeBox.h"
#include "Components/TextBlock.h"
#include "Components/VerticalBox.h"
#include "Components/VerticalBoxSlot.h"
#include "Core/HotUpdateManager.h"
#include "Core/HotUpdateSettings.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "HAL/PlatformApplicationMisc.h"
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

	UTextBlock* AddWrappedText(UWidgetTree& Tree, UVerticalBox& Column, int32 Size, const FLinearColor& Color, float TopPadding)
	{
		UTextBlock* Block = MakeText(Tree, FText::GetEmpty(), Size, Color);
		Block->SetAutoWrapText(true);
		Block->SetWrappingPolicy(ETextWrappingPolicy::AllowPerCharacterWrapping);
		Column.AddChildToVerticalBox(Block)->SetPadding(FMargin(0.0f, TopPadding, 0.0f, 0.0f));
		return Block;
	}

	// 只展示入口路径，不将 URL 中的签名参数或用户凭据带入剪贴板。
	FString DisplayUrl(FString Url)
	{
		int32 Index;
		if (Url.FindChar(TEXT('?'), Index))
		{
			Url.LeftInline(Index);
		}
		if (Url.FindChar(TEXT('#'), Index))
		{
			Url.LeftInline(Index);
		}
		const int32 SchemeEnd = Url.Find(TEXT("://"));
		if (SchemeEnd == INDEX_NONE)
		{
			return FString();
		}
		const int32 HostStart = SchemeEnd + 3;
		const int32 PathStart = Url.Find(TEXT("/"), ESearchCase::CaseSensitive, ESearchDir::FromStart, HostStart);
		const FString Authority = PathStart == INDEX_NONE ? Url : Url.Left(PathStart);
		if (Authority.FindLastChar(TEXT('@'), Index) && Index >= HostStart)
		{
			Url.RemoveAt(HostStart, Index - HostStart + 1);
		}
		return Url;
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
	Frame->SetWidthOverride(908.0f);
	Frame->SetHeightOverride(460.0f);
	UScaleBoxSlot* FrameSlot = CastChecked<UScaleBoxSlot>(Scale->AddChild(Frame));
	FrameSlot->SetHorizontalAlignment(HAlign_Center);
	FrameSlot->SetVerticalAlignment(VAlign_Center);

	UBorder* Card = MakePanel(Tree, PanelColor, 20.0f, FMargin(12.0f));
	Frame->AddChild(Card);
	UHorizontalBox* Columns = Tree.ConstructWidget<UHorizontalBox>();
	Card->SetContent(Columns);

	USizeBox* SidebarSize = Tree.ConstructWidget<USizeBox>();
	SidebarSize->SetWidthOverride(228.0f);
	Columns->AddChildToHorizontalBox(SidebarSize);
	UBorder* Sidebar = MakePanel(Tree, SidebarColor, 12.0f, FMargin(24.0f, 30.0f));
	SidebarSize->AddChild(Sidebar);
	UVerticalBox* Versions = Tree.ConstructWidget<UVerticalBox>();
	UScrollBox* VersionScroll = Tree.ConstructWidget<UScrollBox>();
	Sidebar->SetContent(VersionScroll);
	VersionScroll->AddChild(Versions);

	Versions->AddChildToVerticalBox(MakeText(Tree, LOCTEXT("UpdateSource", "更新来源"), 13, MutedColor));
	ModeText = MakeText(Tree, FText::GetEmpty(), 22, AccentColor, true);
	Versions->AddChildToVerticalBox(ModeText)->SetPadding(FMargin(0.0f, 6.0f, 0.0f, 0.0f));

	USizeBox* Divider = Tree.ConstructWidget<USizeBox>();
	Divider->SetHeightOverride(1.0f);
	Divider->AddChild(MakePanel(Tree, OutlineColor, 0.0f, FMargin(0.0f), 0.0f));
	Versions->AddChildToVerticalBox(Divider)->SetPadding(FMargin(0.0f, 24.0f));

	Versions->AddChildToVerticalBox(MakeText(Tree, LOCTEXT("EmbeddedVersion", "基础版本"), 13, MutedColor));
	BaseVersionText = MakeText(Tree, FText::GetEmpty(), 18, TextColor, true);
	Versions->AddChildToVerticalBox(BaseVersionText)->SetPadding(FMargin(0.0f, 4.0f, 0.0f, 18.0f));
	Versions->AddChildToVerticalBox(MakeText(Tree, LOCTEXT("InstalledVersion", "当前可运行版本"), 13, MutedColor));
	CurrentVersionText = MakeText(Tree, FText::GetEmpty(), 18, TextColor, true);
	CurrentVersionText->SetAutoWrapText(true);
	CurrentVersionText->SetWrappingPolicy(ETextWrappingPolicy::AllowPerCharacterWrapping);
	Versions->AddChildToVerticalBox(CurrentVersionText)->SetPadding(FMargin(0.0f, 4.0f, 0.0f, 18.0f));
	Versions->AddChildToVerticalBox(MakeText(Tree, LOCTEXT("LatestVersion", "服务器/来源最新版本"), 13, MutedColor));
	LatestVersionText = MakeText(Tree, FText::GetEmpty(), 18, TextColor, true);
	LatestVersionText->SetAutoWrapText(true);
	LatestVersionText->SetWrappingPolicy(ETextWrappingPolicy::AllowPerCharacterWrapping);
	Versions->AddChildToVerticalBox(LatestVersionText)->SetPadding(FMargin(0.0f, 4.0f, 0.0f, 0.0f));
	Versions->AddChildToVerticalBox(MakeText(Tree, LOCTEXT("Platform", "运行平台"), 13, MutedColor))
		->SetPadding(FMargin(0.0f, 18.0f, 0.0f, 4.0f));
	Versions->AddChildToVerticalBox(MakeText(Tree, FText::FromString(FPlatformProperties::PlatformName()), 18, TextColor, true));

	UVerticalBox* Main = Tree.ConstructWidget<UVerticalBox>();
	UHorizontalBoxSlot* MainSlot = Columns->AddChildToHorizontalBox(Main);
	MainSlot->SetSize(FSlateChildSize(ESlateSizeRule::Fill));
	MainSlot->SetPadding(FMargin(28.0f, 24.0f, 24.0f, 18.0f));
	Main->AddChildToVerticalBox(MakeText(Tree, LOCTEXT("Title", "游戏更新"), 32, TextColor, true));

	UBorder* Status = MakePanel(Tree, StatusBackground, 12.0f, FMargin(20.0f, 17.0f));
	UVerticalBoxSlot* StatusSlot = Main->AddChildToVerticalBox(Status);
	StatusSlot->SetSize(FSlateChildSize(ESlateSizeRule::Fill));
	StatusSlot->SetPadding(FMargin(0.0f, 16.0f, 0.0f, 18.0f));
	DetailsScroll = Tree.ConstructWidget<UScrollBox>();
	Status->SetContent(DetailsScroll);
	UVerticalBox* StatusContent = Tree.ConstructWidget<UVerticalBox>();
	DetailsScroll->AddChild(StatusContent);

	StatusText = MakeText(Tree, FText::GetEmpty(), 20, AccentColor, true);
	StatusText->SetAutoWrapText(true);
	StatusContent->AddChildToVerticalBox(StatusText);
	ErrorText = AddWrappedText(Tree, *StatusContent, 14, TextColor, 10.0f);
	DetailText = AddWrappedText(Tree, *StatusContent, 14, MutedColor, 8.0f);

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
	ChangesText = AddWrappedText(Tree, *StatusContent, 14, TextColor, 14.0f);

	USizeBox* SourceDivider = Tree.ConstructWidget<USizeBox>();
	SourceDivider->SetHeightOverride(1.0f);
	SourceDivider->AddChild(MakePanel(Tree, OutlineColor, 0.0f, FMargin(0.0f), 0.0f));
	StatusContent->AddChildToVerticalBox(SourceDivider)->SetPadding(FMargin(0.0f, 18.0f, 0.0f, 0.0f));
	SourceText = AddWrappedText(Tree, *StatusContent, 13, MutedColor, 12.0f);

	UHorizontalBox* Actions = Tree.ConstructWidget<UHorizontalBox>();
	USizeBox* ActionsSize = Tree.ConstructWidget<USizeBox>();
	ActionsSize->SetMinDesiredHeight(44.0f);
	ActionsSize->AddChild(Actions);
	UVerticalBoxSlot* ActionsSlot = Main->AddChildToVerticalBox(ActionsSize);
	ActionsSlot->SetHorizontalAlignment(HAlign_Right);
	CopyButtonText = MakeText(Tree, FText::GetEmpty(), 15, TextColor, true);
	CopyButton = MakeAction(Tree, *Actions, *CopyButtonText, false);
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

	CopyButton->OnClicked.AddUniqueDynamic(this, &UHotUpdateStartWidget::HandleCopyClicked);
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

	HotUpdateManager->OnStageChanged.AddUniqueDynamic(this, &UHotUpdateStartWidget::HandleStageChanged);
	HotUpdateManager->OnStateChanged.AddUniqueDynamic(this, &UHotUpdateStartWidget::HandleStateChanged);
	HotUpdateManager->OnDownloadProgress.AddUniqueDynamic(this, &UHotUpdateStartWidget::HandleDownloadProgress);

	HandleStateChanged(HotUpdateManager->GetCurrentState());
	HandleStageChanged(HotUpdateManager->GetStageSnapshot());
}

void UHotUpdateStartWidget::NativeDestruct()
{
	if (UWorld* World = GetWorld())
	{
		World->GetTimerManager().ClearTimer(EnterTimerHandle);
	}
	if (HotUpdateManager)
	{
		HotUpdateManager->OnStageChanged.RemoveDynamic(this, &UHotUpdateStartWidget::HandleStageChanged);
		HotUpdateManager->OnStateChanged.RemoveDynamic(this, &UHotUpdateStartWidget::HandleStateChanged);
		HotUpdateManager->OnDownloadProgress.RemoveDynamic(this, &UHotUpdateStartWidget::HandleDownloadProgress);
		HotUpdateManager = nullptr;
	}
	if (RetryButton)
	{
		CopyButton->OnClicked.RemoveDynamic(this, &UHotUpdateStartWidget::HandleCopyClicked);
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
	const FString Source = bLocal ? Settings.GetLocalSourceFullPath() : DisplayUrl(Settings.ManifestUrl);
	SourceText->SetText(FText::Format(bLocal ? LOCTEXT("SourceFolder", "本地目录\n{0}") : LOCTEXT("SourceUrl", "版本入口\n{0}"),
		Source.IsEmpty() ? LOCTEXT("NoSource", "未配置有效地址") : FText::FromString(Source)));

	const bool bShowChanges = Result.bHasUpdate && Result.LatestVersion.bIsValid;
	ChangesText->SetVisibility(bShowChanges ? ESlateVisibility::HitTestInvisible : ESlateVisibility::Collapsed);
	if (bShowChanges)
	{
		ChangesText->SetText(FText::Format(LOCTEXT("Changes", "补丁包变更    新增 {0}    修改 {1}    删除 {2}    跳过 {3}"),
			FText::AsNumber(Result.AddedContainerCount), FText::AsNumber(Result.ModifiedContainerCount),
			FText::AsNumber(Result.DeletedContainerCount), FText::AsNumber(Result.SkippedContainerCount)));
	}

	switch (NewState)
	{
	case EHotUpdateState::Idle:
		if (Result.LatestVersion.bIsValid && !Result.bHasUpdate && Result.ErrorCode == EHotUpdateError::None)
		{
			ShowReady(LOCTEXT("UpToDate", "当前已是最新版本"));
		}
		else
		{
			ShowStatus(LOCTEXT("ReadyToCheck", "准备检查更新"),
				Settings.bAutoCheckOnStartup ? LOCTEXT("AutoCheck", "即将自动检查可用版本。") :
				LOCTEXT("ManualCheck", "点击“检查更新”查看可用版本和补丁大小。"), AccentColor);
			CheckButtonText->SetText(LOCTEXT("CheckUpdates", "检查更新"));
			ShowActions(RetryButton, !Settings.bAutoCheckOnStartup);
		}
		break;
	case EHotUpdateState::CheckingVersion:
		ShowStatus(bLocal ? LOCTEXT("CheckingLocal", "正在检查本地更新") : LOCTEXT("CheckingOnline", "正在检查服务器版本"),
			LOCTEXT("CheckingDetail", "正在读取版本信息并比对本地补丁。"), AccentColor, true);
		ProgressBar->SetIsMarquee(true);
		ShowActions(nullptr, false);
		break;
	case EHotUpdateState::UpdateAvailable:
		ShowStatus(LOCTEXT("NewVersion", "发现可用更新"), Result.UpdateContainers.IsEmpty()
			? LOCTEXT("MetadataOnly", "仅更新版本信息，无需传输补丁文件。")
			: FText::Format(LOCTEXT("UpdateSize", "{0} 个补丁包 · {1}"),
				FText::AsNumber(Result.UpdateContainers.Num()), FormatSize(Result.IncrementalDownloadSize)), AccentColor);
		DownloadButtonText->SetText(Result.UpdateContainers.IsEmpty() ? LOCTEXT("ApplyVersion", "应用更新") :
			(bLocal ? LOCTEXT("InstallLocal", "安装本地更新") : LOCTEXT("DownloadUpdate", "下载更新")));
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

void UHotUpdateStartWidget::HandleStageChanged(const FHotUpdateStageSnapshot& Snapshot)
{
	if (!HotUpdateManager || !StatusText) return;
	UpdateVersionLabel();
	if (Snapshot.Stage == EHotUpdateStage::AwaitingConfirmation) return;
	if (Snapshot.Stage == EHotUpdateStage::Ready)
	{
		ShowReady(LOCTEXT("ResourcesReady", "资源已就绪"));
		return;
	}
	if (Snapshot.Stage == EHotUpdateStage::Fallback || Snapshot.Stage == EHotUpdateStage::Incomplete)
	{
		if (HotUpdateManager->GetCurrentState() == EHotUpdateState::Failed)
		{
			const FHotUpdateVersionCheckResult& Result = HotUpdateManager->GetVersionCheckResult();
			ShowError(Result.ErrorCode, Result.ErrorMessage);
			return;
		}
		ShowStatus(Snapshot.bResourcesReady ? LOCTEXT("LocalAvailable", "可使用本地资源") : LOCTEXT("IncompleteResources", "资源不完整，需要更新"),
			FText::FromString(Snapshot.Message), Snapshot.bResourcesReady ? SuccessColor : ErrorColor);
		ShowActions(RetryButton, Snapshot.bResourcesReady);
		return;
	}
	const bool bTransfer = Snapshot.Stage == EHotUpdateStage::Transferring || Snapshot.Stage == EHotUpdateStage::Paused;
	ShowStatus(FText::FromString(Snapshot.Message), FText::GetEmpty(), AccentColor, true);
	ProgressBar->SetIsMarquee(Snapshot.bBusy && Snapshot.Total <= 0);
	ProgressBar->SetPercent(Snapshot.Total > 0 ? static_cast<float>(Snapshot.Completed) / Snapshot.Total : 0.0f);
	if (Snapshot.Total > 0)
		DetailText->SetText(FText::FromString(FString::Printf(TEXT("%lld / %lld"), Snapshot.Completed, Snapshot.Total)));
	ShowActions(nullptr, false);
	if (bTransfer) HandleDownloadProgress(HotUpdateManager->GetDownloadProgress());
}

void UHotUpdateStartWidget::HandleDownloadProgress(const FHotUpdateProgress& Progress)
{
	const EHotUpdateState State = HotUpdateManager->GetCurrentState();
	if (State != EHotUpdateState::Downloading && State != EHotUpdateState::Paused)
	{
		return;
	}

	const bool bActive = State == EHotUpdateState::Downloading;
	const bool bKnownSize = Progress.TotalBytes > 0;
	const float Fraction = bKnownSize ? FMath::Clamp(static_cast<float>(Progress.DownloadedBytes) / Progress.TotalBytes, 0.0f, 1.0f) : 0.0f;
	ProgressBar->SetIsMarquee(bActive && !bKnownSize);
	ProgressBar->SetPercent(Fraction);
	FText ProgressText = bKnownSize
		? FText::Format(LOCTEXT("Progress", "{0} · {1} / {2}"), FText::AsPercent(Fraction),
			FormatSize(Progress.DownloadedBytes), FormatSize(Progress.TotalBytes))
		: FText::Format(LOCTEXT("Transferred", "已传输 {0}"), FormatSize(Progress.DownloadedBytes));
	if (bActive && Progress.DownloadSpeed >= 1.0f)
	{
		ProgressText = FText::Format(LOCTEXT("ProgressRate", "{0} · {1}/s"), ProgressText, FormatSize(static_cast<int64>(Progress.DownloadSpeed)));
	}
	if (Progress.TotalFiles > 0)
	{
		ProgressText = FText::Format(LOCTEXT("FileCount", "{0}\n已完成 {1} / {2} 个文件"), ProgressText,
			FText::AsNumber(Progress.CurrentFileIndex), FText::AsNumber(Progress.TotalFiles));
	}
	if (bActive && bKnownSize && Progress.RemainingTime > 0 && Fraction < 1.0f)
	{
		ProgressText = FText::Format(LOCTEXT("Remaining", "{0} · 预计剩余 {1}"), ProgressText,
			FText::AsTimespan(FTimespan::FromSeconds(FMath::CeilToDouble(Progress.RemainingTime))));
	}
	DetailText->SetText(ProgressText);
}

void UHotUpdateStartWidget::HandleCopyClicked()
{
	const FString Report = FString::Printf(TEXT("%s\n%s\n%s\n%s\n%s -> %s"),
		*StatusText->GetText().ToString(), *ErrorText->GetText().ToString(), *DetailText->GetText().ToString(),
		*SourceText->GetText().ToString(), *CurrentVersionText->GetText().ToString(), *LatestVersionText->GetText().ToString());
	FPlatformApplicationMisc::ClipboardCopy(*Report);
	CopyButtonText->SetText(LOCTEXT("Copied", "已复制"));
}

void UHotUpdateStartWidget::ShowError(EHotUpdateError ErrorType, const FString& ErrorMessage)
{
	FText Title = LOCTEXT("Error", "更新未完成");
	FText Detail = LOCTEXT("RetryAdvice", "请重新检查更新，若仍失败，请复制错误信息反馈。");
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
		Detail = LOCTEXT("TransferAdvice", "请检查补丁来源、磁盘空间和写入权限。");
		break;
	case EHotUpdateError::VerificationFailed:
		Title = LOCTEXT("VerificationFailed", "补丁校验失败");
		Detail = LOCTEXT("VerificationAdvice", "请确认补丁文件完整，且与版本清单一致。");
		break;
	case EHotUpdateError::InstallFailed:
		Title = LOCTEXT("InstallFailed", "更新安装失败");
		Detail = LOCTEXT("InstallAdvice", "请检查补丁包和本地更新目录的读写权限。");
		break;
	default:
		break;
	}

	ShowStatus(Title, Detail, ErrorColor);
	const FString Code = StaticEnum<EHotUpdateError>()->GetNameStringByValue(static_cast<int64>(ErrorType));
	ErrorText->SetText(FText::Format(LOCTEXT("ErrorDetails", "错误代码  {0}\n{1}"), FText::FromString(Code),
		ErrorMessage.IsEmpty() ? LOCTEXT("NoReason", "未返回详细原因，请查看游戏日志。") : FText::FromString(ErrorMessage)));
	ErrorText->SetVisibility(ESlateVisibility::HitTestInvisible);
	CopyButtonText->SetText(LOCTEXT("CopyError", "复制错误信息"));
	CopyButton->SetVisibility(ESlateVisibility::Visible);
	CheckButtonText->SetText(LOCTEXT("CheckAgain", "重新检查"));
	const bool bReady = HotUpdateManager && HotUpdateManager->CanEnterGame();
	DetailText->SetText(FText::FromString(Detail.ToString() + TEXT("\n") + (HotUpdateManager ? HotUpdateManager->GetResourceStatus() : TEXT("资源状态未知，不能进入游戏"))));
	ShowActions(RetryButton, bReady);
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
	const bool bCanEnter = HotUpdateManager && HotUpdateManager->CanEnterGame() && !UHotUpdateSettings::Get()->TargetGameMap.IsEmpty();
	if (!bCanEnter)
	{
		ShowStatus(LOCTEXT("ResourcesIncomplete", "资源尚未就绪"), FText::FromString(HotUpdateManager ? HotUpdateManager->GetResourceStatus() : TEXT("热更服务不可用")), ErrorColor);
		ShowActions(RetryButton, false);
		return;
	}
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
	if (!HotUpdateManager || !HotUpdateManager->CanEnterGame() || !World || !Settings.bAutoEnterTargetMap || Settings.TargetGameMap.IsEmpty())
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
	if (!HotUpdateManager)
	{
		if (UGameInstance* Instance = GetGameInstance()) HotUpdateManager = Instance->GetSubsystem<UHotUpdateManager>();
	}
	if (!HotUpdateManager || !HotUpdateManager->CanEnterGame())
	{
		if (StatusText) ShowStatus(LOCTEXT("EntryBlocked", "资源不完整，需要更新或修复"),
			FText::FromString(HotUpdateManager ? HotUpdateManager->GetResourceStatus() : TEXT("热更服务不可用")), ErrorColor);
		return;
	}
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
	DetailsScroll->ScrollToStart();
	ErrorText->SetText(FText::GetEmpty());
	ErrorText->SetVisibility(ESlateVisibility::Collapsed);
	CopyButton->SetVisibility(ESlateVisibility::Collapsed);
	StatusText->SetColorAndOpacity(FSlateColor(Color));
	DetailText->SetText(Detail);
	ProgressBar->SetIsMarquee(false);
	ProgressBar->SetPercent(0.0f);
	ProgressBar->GetParent()->SetVisibility(bShowProgress ? ESlateVisibility::HitTestInvisible : ESlateVisibility::Collapsed);
}

void UHotUpdateStartWidget::ShowActions(UButton* Primary, bool bCanEnter)
{
	bCanEnter = bCanEnter && HotUpdateManager && HotUpdateManager->CanEnterGame() && !UHotUpdateSettings::Get()->TargetGameMap.IsEmpty();
	EnterButton->SetIsEnabled(bCanEnter);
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
	const FHotUpdateVersionInfo Base = HotUpdateManager->GetBaseVersion();
	BaseVersionText->SetText(Base.bIsValid ? FText::FromString(Base.ToString()) : LOCTEXT("UnknownBase", "未知"));
	CurrentVersionText->SetText(HotUpdateManager->CanEnterGame() && Current.bIsValid ? FText::FromString(Current.ToString()) : LOCTEXT("NoRunnableVersion", "未就绪"));
	LatestVersionText->SetText(Latest.bIsValid ? FText::FromString(Latest.ToString()) : LOCTEXT("UnknownVersion", "未知"));
	ModeText->SetText(HotUpdateManager->GetUpdateMode() == EHotUpdateMode::Local ? LOCTEXT("LocalMode", "本地补丁") : LOCTEXT("OnlineMode", "联机更新"));
}

#undef LOCTEXT_NAMESPACE

#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateLauncherErrorTest, "HotUpdate.Launcher.ErrorDetails",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateLauncherErrorTest::RunTest(const FString& Parameters)
{
	TestEqual(TEXT("Display URL excludes credentials and signatures"),
		DisplayUrl(TEXT("https://user:pass@example.com/@release/latest.json?token=private#part")),
		FString(TEXT("https://example.com/@release/latest.json")));

	UHotUpdateStartWidget* Launcher = NewObject<UHotUpdateStartWidget>();
	Launcher->Initialize();
	Launcher->BuildLayout();
	Launcher->ShowError(EHotUpdateError::NetworkError, TEXT("HTTP 502"));
	const FString Details = Launcher->ErrorText->GetText().ToString();
	TestTrue(TEXT("Code and HTTP status appear inline"), Launcher->ErrorText->GetVisibility() == ESlateVisibility::HitTestInvisible
		&& Details.Contains(TEXT("NetworkError")) && Details.Contains(TEXT("HTTP 502")));
	TestTrue(TEXT("Copy and retry are available"), Launcher->CopyButton->GetVisibility() == ESlateVisibility::Visible
		&& Launcher->RetryButton->GetVisibility() == ESlateVisibility::Visible);

	Launcher->ShowStatus(FText::GetEmpty(), FText::GetEmpty(), AccentColor, true);
	TestTrue(TEXT("Retry clears previous error"), Launcher->ErrorText->GetText().IsEmpty()
		&& Launcher->ErrorText->GetVisibility() == ESlateVisibility::Collapsed
		&& Launcher->CopyButton->GetVisibility() == ESlateVisibility::Collapsed);
	return true;
}
#endif
