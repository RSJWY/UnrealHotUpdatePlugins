// Copyright czm. All Rights Reserved.

#include "Widgets/HotUpdateReleaseOrganizationPanel.h"
#include "HotUpdateUtils.h"
#include "Async/Async.h"
#include "DesktopPlatformModule.h"
#include "Framework/Application/SlateApplication.h"
#include "IDesktopPlatform.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Input/SEditableTextBox.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SWindow.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "HotUpdateReleaseOrganization"

void SHotUpdateReleaseOrganizationPanel::Construct(const FArguments& InArgs)
{
	for (EHotUpdatePlatform Platform : { EHotUpdatePlatform::Windows, EHotUpdatePlatform::Android, EHotUpdatePlatform::IOS, EHotUpdatePlatform::Linux })
	{
		PlatformOptions.Add(MakeShared<EHotUpdatePlatform>(Platform));
	}
	SelectedPlatformItem = PlatformOptions[0];
	RefreshVersions();

	ChildSlot
	[
		SNew(SScrollBox)
		+ SScrollBox::Slot().Padding(12)
		[
			SNew(SVerticalBox)
			+ SVerticalBox::Slot().AutoHeight().Padding(0, 0, 0, 8)
			[
				SNew(STextBlock)
				.Text(LOCTEXT("Description", "构建仍是一版本一目录。本页按需把目标 manifest 的完整引用闭包整理成联机发布目录或离线直读目录；输出目录必须为空。"))
				.AutoWrapText(true)
			]
			+ SVerticalBox::Slot().AutoHeight().Padding(0, 4)
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
				[
					SNew(SBox).WidthOverride(90)[SNew(STextBlock).Text(LOCTEXT("Platform", "目标平台"))]
				]
				+ SHorizontalBox::Slot().FillWidth(1)
				[
					SNew(SComboBox<TSharedPtr<EHotUpdatePlatform>>)
					.OptionsSource(&PlatformOptions)
					.InitiallySelectedItem(SelectedPlatformItem)
					.OnGenerateWidget(this, &SHotUpdateReleaseOrganizationPanel::MakePlatformItem)
					.OnSelectionChanged_Lambda([this](TSharedPtr<EHotUpdatePlatform> Item, ESelectInfo::Type)
					{
						if (Item.IsValid()) { SelectedPlatformItem = Item; SelectedPlatform = *Item; RefreshVersions(); }
					})
					.Content()[SNew(STextBlock).Text(this, &SHotUpdateReleaseOrganizationPanel::GetPlatformText)]
				]
			]
			+ SVerticalBox::Slot().AutoHeight().Padding(0, 4)
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
				[
					SNew(SBox).WidthOverride(90)[SNew(STextBlock).Text(LOCTEXT("Version", "目标版本"))]
				]
				+ SHorizontalBox::Slot().FillWidth(1)
				[
					SAssignNew(VersionComboBox, SComboBox<TSharedPtr<FHotUpdateVersionSelectItem>>)
					.OptionsSource(&VersionOptions)
					.OnGenerateWidget(this, &SHotUpdateReleaseOrganizationPanel::MakeVersionItem)
					.OnSelectionChanged_Lambda([this](TSharedPtr<FHotUpdateVersionSelectItem> Item, ESelectInfo::Type) { SelectedVersion = Item; })
					.Content()[SNew(STextBlock).Text(this, &SHotUpdateReleaseOrganizationPanel::GetVersionText)]
				]
			]
			+ SVerticalBox::Slot().AutoHeight().Padding(0, 4)
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
				[
					SNew(SBox).WidthOverride(90)[SNew(STextBlock).Text(LOCTEXT("Output", "输出目录"))]
				]
				+ SHorizontalBox::Slot().FillWidth(1)
				[
					SAssignNew(OutputTextBox, SEditableTextBox)
					.HintText(LOCTEXT("OutputHint", "留空则生成到 Saved/HotUpdateBuild/Release 下"))
					.OnTextChanged_Lambda([this](const FText& Text) { OutputDirectory = Text.ToString(); })
				]
				+ SHorizontalBox::Slot().AutoWidth().Padding(6, 0, 0, 0)
				[
					SNew(SButton).Text(LOCTEXT("Browse", "浏览")).OnClicked(this, &SHotUpdateReleaseOrganizationPanel::BrowseOutputDirectory)
				]
			]
			+ SVerticalBox::Slot().AutoHeight().Padding(0, 8)
			[
				SNew(SCheckBox)
				.IsChecked_Lambda([this] { return bAllowRollback ? ECheckBoxState::Checked : ECheckBoxState::Unchecked; })
				.OnCheckStateChanged_Lambda([this](ECheckBoxState State) { bAllowRollback = State == ECheckBoxState::Checked; })
				.Content()[SNew(STextBlock).Text(LOCTEXT("Rollback", "联机 latest.json 显式允许回滚到低于客户端当前版本的目标"))]
			]
			+ SVerticalBox::Slot().AutoHeight().Padding(0, 8)
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot().AutoWidth().Padding(0, 0, 8, 0)
				[
					SNew(SButton)
					.Text(LOCTEXT("GenerateOnline", "生成联机目录"))
					.ToolTipText(LOCTEXT("OnlineTooltip", "<originVersion>/<平台>/... + latest.json，仅目标清单引用闭包"))
					.IsEnabled(this, &SHotUpdateReleaseOrganizationPanel::CanOrganize)
					.OnClicked_Lambda([this] { return Generate(EHotUpdateReleaseLayout::Online); })
				]
				+ SHorizontalBox::Slot().AutoWidth()
				[
					SNew(SButton)
					.Text(LOCTEXT("GenerateOffline", "生成离线完整目录"))
					.ToolTipText(LOCTEXT("OfflineTooltip", "根 manifest.json + <originVersion>/...，客户端全量校验后直接挂载"))
					.IsEnabled(this, &SHotUpdateReleaseOrganizationPanel::CanOrganize)
					.OnClicked_Lambda([this] { return Generate(EHotUpdateReleaseLayout::Offline); })
				]
			]
			+ SVerticalBox::Slot().AutoHeight().Padding(0, 8)
			[
				SAssignNew(StatusText, STextBlock).AutoWrapText(true)
			]
		]
	];
}

void SHotUpdateReleaseOrganizationPanel::RefreshVersions()
{
	VersionOptions.Reset();
	for (const FHotUpdateVersionSelectItem& Item : VersionManager.GetSelectableVersions(SelectedPlatform))
	{
		VersionOptions.Add(MakeShared<FHotUpdateVersionSelectItem>(Item));
	}
	SelectedVersion = VersionOptions.IsEmpty() ? nullptr : VersionOptions[0];
	if (VersionComboBox.IsValid())
	{
		VersionComboBox->SetSelectedItem(SelectedVersion);
		VersionComboBox->RefreshOptions();
	}
}

TSharedRef<SWidget> SHotUpdateReleaseOrganizationPanel::MakePlatformItem(TSharedPtr<EHotUpdatePlatform> Item) const
{
	return SNew(STextBlock).Text(Item.IsValid() ? HotUpdateUtils::GetPlatformDisplayName(*Item) : FText::GetEmpty());
}

TSharedRef<SWidget> SHotUpdateReleaseOrganizationPanel::MakeVersionItem(TSharedPtr<FHotUpdateVersionSelectItem> Item) const
{
	return SNew(STextBlock).Text(FText::FromString(Item.IsValid() ? Item->DisplayName : FString()));
}

FText SHotUpdateReleaseOrganizationPanel::GetPlatformText() const
{
	return HotUpdateUtils::GetPlatformDisplayName(SelectedPlatform);
}

FText SHotUpdateReleaseOrganizationPanel::GetVersionText() const
{
	return SelectedVersion.IsValid() ? FText::FromString(SelectedVersion->DisplayName) : LOCTEXT("NoVersion", "没有已注册版本");
}

FReply SHotUpdateReleaseOrganizationPanel::BrowseOutputDirectory()
{
	FString Selected;
	TSharedPtr<SWindow> Parent = FSlateApplication::Get().FindBestParentWindowForDialogs(nullptr);
	void* Handle = Parent.IsValid() ? Parent->GetNativeWindow()->GetOSWindowHandle() : nullptr;
	if (FDesktopPlatformModule::Get() && FDesktopPlatformModule::Get()->OpenDirectoryDialog(Handle, LOCTEXT("SelectOutput", "选择空输出目录").ToString(), OutputDirectory, Selected))
	{
		OutputDirectory = Selected;
		OutputTextBox->SetText(FText::FromString(Selected));
	}
	return FReply::Handled();
}

FReply SHotUpdateReleaseOrganizationPanel::Generate(EHotUpdateReleaseLayout Layout)
{
	if (bIsOrganizing || !SelectedVersion.IsValid()) return FReply::Handled();
	FHotUpdateReleaseOrganizeConfig Config;
	Config.TargetVersion = VersionManager.GetVersionInfo(SelectedVersion->VersionString, SelectedPlatform);
	Config.Layout = Layout;
	Config.bAllowRollback = bAllowRollback;
	Config.OutputDirectory = OutputDirectory.TrimStartAndEnd();
	if (Config.OutputDirectory.IsEmpty())
	{
		const FString Kind = Layout == EHotUpdateReleaseLayout::Online ? TEXT("Online") : TEXT("Offline");
		Config.OutputDirectory = HotUpdateUtils::GetBuildRootDir() / TEXT("Release")
			/ FString::Printf(TEXT("%s_%s_%s"), *Kind, *SelectedVersion->VersionString, *HotUpdateUtils::GetPlatformString(SelectedPlatform));
	}
	bIsOrganizing = true;
	StatusText->SetText(LOCTEXT("Organizing", "正在校验来源文件并整理目录..."));
	TWeakPtr<SHotUpdateReleaseOrganizationPanel> WeakThis = StaticCastSharedRef<SHotUpdateReleaseOrganizationPanel>(AsShared());
	Async(EAsyncExecution::ThreadPool, [WeakThis, Config]()
	{
		const FHotUpdateReleaseOrganizeResult Result = FHotUpdateReleaseOrganizer::Organize(Config);
		AsyncTask(ENamedThreads::GameThread, [WeakThis, Result]()
		{
			if (TSharedPtr<SHotUpdateReleaseOrganizationPanel> Self = WeakThis.Pin())
			{
				Self->bIsOrganizing = false;
				Self->StatusText->SetText(FText::FromString(Result.bSuccess
					? FString::Printf(TEXT("整理完成：%s\n%d 个文件，%s"), *Result.OutputDirectory, Result.FileCount, *HotUpdateUtils::FormatFileSize(Result.TotalBytes))
					: TEXT("整理失败：") + Result.ErrorMessage));
			}
		});
	});
	return FReply::Handled();
}

#undef LOCTEXT_NAMESPACE
