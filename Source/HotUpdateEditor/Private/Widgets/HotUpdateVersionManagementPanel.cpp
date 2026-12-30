// Copyright czm. All Rights Reserved.

#include "Widgets/HotUpdateVersionManagementPanel.h"
#include "Widgets/HotUpdateMainWindow.h"
#include "Widgets/HotUpdateVersionTree.h"
#include "HotUpdateUtils.h"
#include "HotUpdateEditor.h"
#include "HotUpdateNotificationHelper.h"
#include "HAL/PlatformApplicationMisc.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformFileManager.h"
#include "HAL/FileManager.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "Framework/Application/SlateApplication.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/MessageDialog.h"
#include "Misc/Paths.h"
#include "Styling/AppStyle.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SNullWidget.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Input/SComboButton.h"
#include "Widgets/Input/SSearchBox.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/SOverlay.h"
#include "Widgets/SWindow.h"
#include "Widgets/Layout/SWrapBox.h"
#include "Widgets/Text/STextBlock.h"
#include "Widgets/Views/SExpanderArrow.h"
#include "Widgets/Views/STreeView.h"
#include "Widgets/Views/STableRow.h"
#include "Widgets/Notifications/SNotificationList.h"

#define LOCTEXT_NAMESPACE "HotUpdateVersionManagementPanel"

static const FName ColumnVersion("Version");
static const FName ColumnPlatform("Platform");
static const FName ColumnKind("Kind");
static const FName ColumnBaseVersion("BaseVersion");
static const FName ColumnCreatedTime("CreatedTime");
static const FName ColumnAction("Action");

namespace
{
	// 仅用于面板下拉框与本地视图状态，不写入版本注册表（注册表平台索引须与 EHotUpdatePlatform 保持一致）。
	constexpr EHotUpdatePlatform AllPlatformsOption = static_cast<EHotUpdatePlatform>(255);

	bool IsAllPlatformsValue(const EHotUpdatePlatform Platform)
	{
		return static_cast<uint8>(Platform) == static_cast<uint8>(AllPlatformsOption);
	}

	FString GetPlatformSectionSuffix(const EHotUpdatePlatform Platform)
	{
		return IsAllPlatformsValue(Platform) ? TEXT("All") : HotUpdateUtils::GetPlatformString(Platform);
	}
}

class SHotUpdateVersionTreeRow : public SMultiColumnTableRow<TSharedPtr<FHotUpdateVersionTreeItem>>
{
public:
	SLATE_BEGIN_ARGS(SHotUpdateVersionTreeRow) {}
		SLATE_ARGUMENT(TSharedPtr<FHotUpdateVersionTreeItem>, Item)
		SLATE_ARGUMENT(TWeakPtr<SHotUpdateVersionManagementPanel>, OwnerPanel)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs, const TSharedRef<STableViewBase>& InOwnerTableView)
	{
		Item = InArgs._Item;
		OwnerPanel = InArgs._OwnerPanel;
		SMultiColumnTableRow<TSharedPtr<FHotUpdateVersionTreeItem>>::Construct(
			FSuperRowType::FArguments().Padding(FMargin(0, 5)), InOwnerTableView);
	}

	virtual TSharedRef<SWidget> GenerateWidgetForColumn(const FName& ColumnName) override
	{
		const TSharedPtr<FHotUpdateVersionSelectItem> Version = Item->Version;
		if (ColumnName == ColumnVersion)
		{
			const bool bGroup = !Version.IsValid() || Version->PackageKind == EHotUpdatePackageKind::Base;
			return SNew(SHorizontalBox)
				+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
				[
					SNew(SExpanderArrow, SharedThis(this)).IndentAmount(16.0f)
				]
				+ SHorizontalBox::Slot().FillWidth(1.0f).VAlign(VAlign_Center)
				[
					SNew(STextBlock)
					.Text(Version.IsValid() ? FText::FromString(Version->VersionString) : LOCTEXT("Unresolved", "未找到基准版本"))
					.Font(FAppStyle::GetFontStyle(bGroup ? "NormalFontBold" : "NormalFont"))
					.OverflowPolicy(ETextOverflowPolicy::Ellipsis)
					.ToolTipText(bGroup
						? LOCTEXT("GroupTooltip", "展开查看归属于此基础包的热更。缺失上游或循环引用的热更会单独分组。")
						: FText::FromString(Version->VersionString))
				]
				+ SHorizontalBox::Slot().AutoWidth().Padding(8, 0).VAlign(VAlign_Center)
				[
					SNew(STextBlock)
					.Visibility(bGroup ? EVisibility::Visible : EVisibility::Collapsed)
					.Text(FText::Format(LOCTEXT("PatchCount", "{0} 个热更"), FText::AsNumber(Item->Children.Num())))
					.ColorAndOpacity(FSlateColor::UseSubduedForeground())
				];
		}
		if (ColumnName == ColumnPlatform)
		{
			return SNew(STextBlock).Text(Version.IsValid()
				? FText::FromString(HotUpdateUtils::GetPlatformString(Version->Platform)) : LOCTEXT("None", "—"));
		}
		if (ColumnName == ColumnKind)
		{
			const bool bBase = Version.IsValid() && Version->PackageKind == EHotUpdatePackageKind::Base;
			return SNew(STextBlock)
				.Text(!Version.IsValid() ? LOCTEXT("InvalidBaseline", "基准异常")
					: bBase ? LOCTEXT("BasePackage", "基础包") : LOCTEXT("PatchPackage", "热更包"))
				.ColorAndOpacity(bBase ? FLinearColor(0.35f, 0.75f, 0.4f) : FLinearColor(0.9f, 0.65f, 0.3f));
		}
		if (ColumnName == ColumnBaseVersion)
		{
			return SNew(STextBlock)
				.Text(Version.IsValid() && Version->PackageKind == EHotUpdatePackageKind::Patch
					? FText::FromString(Version->BaseVersion) : LOCTEXT("None", "—"));
		}
		if (ColumnName == ColumnCreatedTime)
		{
			return SNew(STextBlock).Text(Version.IsValid()
				? FText::FromString(Version->CreatedTime.ToString(TEXT("%Y-%m-%d %H:%M"))) : FText::GetEmpty());
		}
		if (ColumnName == ColumnAction && Version.IsValid())
		{
			return SNew(SComboButton)
				.ButtonStyle(FAppStyle::Get(), "SimpleButton")
				.HasDownArrow(false)
				.ToolTipText(LOCTEXT("VersionActions", "版本操作"))
				.OnGetMenuContent_Lambda([WeakOwner = OwnerPanel, Version]() -> TSharedRef<SWidget>
				{
					if (const TSharedPtr<SHotUpdateVersionManagementPanel> Owner = WeakOwner.Pin())
					{
						return Owner->CreateVersionMenu(Version);
					}
					return SNullWidget::NullWidget;
				})
				.ButtonContent()
				[
					SNew(STextBlock).Text(LOCTEXT("More", "…"))
				];
		}
		return SNullWidget::NullWidget;
	}

private:
	TSharedPtr<FHotUpdateVersionTreeItem> Item;
	TWeakPtr<SHotUpdateVersionManagementPanel> OwnerPanel;
};

void SHotUpdateVersionManagementPanel::Construct(const FArguments& InArgs)
{
	OnCreatePatch = InArgs._OnCreatePatch;
	TreeModel = MakeShared<FHotUpdateVersionTreeModel>();
	for (EHotUpdatePlatform Platform : { EHotUpdatePlatform::Windows, EHotUpdatePlatform::Android, EHotUpdatePlatform::IOS, EHotUpdatePlatform::Linux })
	{
		PlatformOptions.Add(MakeShared<EHotUpdatePlatform>(Platform));
	}
	PlatformOptions.Add(MakeShared<EHotUpdatePlatform>(AllPlatformsOption));
	SelectedPlatform = PlatformOptions[0];
	LoadViewStates();

	ChildSlot
	[
		SNew(SVerticalBox)
		+ SVerticalBox::Slot().AutoHeight().Padding(8)
		[
			CreateToolBar()
		]
		+ SVerticalBox::Slot().FillHeight(1.0f).Padding(8, 0)
		[
			CreateVersionList()
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(8)
		[
			CreateSelectionDetails()
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(8, 0, 8, 8)
		[
			CreateStatusBar()
		]
	];
	RefreshVersionList();
}

SHotUpdateVersionManagementPanel::~SHotUpdateVersionManagementPanel()
{
	SaveViewStates();
}

TSharedRef<SWidget> SHotUpdateVersionManagementPanel::CreateToolBar()
{
	return SNew(SWrapBox).UseAllottedSize(true).InnerSlotPadding(FVector2D(8, 6))
		+ SWrapBox::Slot()
		[
			SNew(SButton).Text(LOCTEXT("Refresh", "刷新"))
			.OnClicked(this, &SHotUpdateVersionManagementPanel::OnRefreshClicked)
		]
		+ SWrapBox::Slot().VAlign(VAlign_Center)
		[
			SNew(STextBlock).Text(LOCTEXT("PlatformLabel", "平台"))
		]
		+ SWrapBox::Slot()
		[
			SNew(SComboBox<TSharedPtr<EHotUpdatePlatform>>)
			.OptionsSource(&PlatformOptions)
			.OnGenerateWidget(this, &SHotUpdateVersionManagementPanel::GeneratePlatformComboBoxItem)
			.OnSelectionChanged(this, &SHotUpdateVersionManagementPanel::OnPlatformSelected)
			.InitiallySelectedItem(SelectedPlatform)
			[
				SNew(STextBlock).Text(this, &SHotUpdateVersionManagementPanel::GetSelectedPlatformText)
			]
		]
		+ SWrapBox::Slot()
		[
			SNew(SBox).WidthOverride(220)
			[
				SNew(SSearchBox).HintText(LOCTEXT("SearchHint", "搜索版本号…"))
				.OnTextChanged(this, &SHotUpdateVersionManagementPanel::OnSearchTextChanged)
			]
		]
		+ SWrapBox::Slot()
		[
			SNew(SButton).Text(LOCTEXT("ExpandAll", "全部展开"))
			.OnClicked(this, &SHotUpdateVersionManagementPanel::SetAllExpanded, true)
		]
		+ SWrapBox::Slot()
		[
			SNew(SButton).Text(LOCTEXT("CollapseAll", "全部折叠"))
			.OnClicked(this, &SHotUpdateVersionManagementPanel::SetAllExpanded, false)
		];
}

TSharedRef<SWidget> SHotUpdateVersionManagementPanel::CreateVersionList()
{
	return SNew(SOverlay)
		+ SOverlay::Slot()
		[
			SAssignNew(VersionTreeView, STreeView<TSharedPtr<FHotUpdateVersionTreeItem>>)
			.TreeItemsSource(&TreeModel->VisibleRoots)
			.OnGenerateRow(this, &SHotUpdateVersionManagementPanel::OnGenerateVersionListRow)
			.OnGetChildren(this, &SHotUpdateVersionManagementPanel::OnGetVersionChildren)
			.OnSelectionChanged(this, &SHotUpdateVersionManagementPanel::OnVersionListSelectionChanged)
			.OnExpansionChanged(this, &SHotUpdateVersionManagementPanel::OnExpansionChanged)
			.SelectionMode(ESelectionMode::Single)
			.HeaderRow
			(
				SNew(SHeaderRow)
				+ SHeaderRow::Column(ColumnVersion).DefaultLabel(LOCTEXT("VersionHeader", "版本 / 归属基础包")).FillWidth(1.0f)
				+ SHeaderRow::Column(ColumnPlatform).DefaultLabel(LOCTEXT("PlatformHeader", "平台")).FixedWidth(90)
				+ SHeaderRow::Column(ColumnKind).DefaultLabel(LOCTEXT("KindHeader", "类型")).FixedWidth(80)
				+ SHeaderRow::Column(ColumnBaseVersion).DefaultLabel(LOCTEXT("BaseVersionHeader", "直接基于")).FixedWidth(120)
				+ SHeaderRow::Column(ColumnCreatedTime).DefaultLabel(LOCTEXT("CreatedTimeHeader", "创建时间")).FixedWidth(160)
				+ SHeaderRow::Column(ColumnAction).DefaultLabel(LOCTEXT("ActionHeader", "操作")).FixedWidth(50)
			)
		]
		+ SOverlay::Slot().HAlign(HAlign_Center).VAlign(VAlign_Center).Padding(16)
		[
			SNew(STextBlock).AutoWrapText(true)
			.Visibility_Lambda([this]() { return TreeModel->VisibleRoots.IsEmpty() ? EVisibility::HitTestInvisible : EVisibility::Collapsed; })
			.Text_Lambda([this]()
			{
				return TreeModel->Roots.IsEmpty() ? LOCTEXT("EmptyVersions", "尚无已注册版本。构建基础版本后会显示在这里。")
					: LOCTEXT("NoSearchResults", "没有匹配的版本，请尝试其他版本号。");
			})
		];
}

TSharedRef<SWidget> SHotUpdateVersionManagementPanel::CreateSelectionDetails()
{
	return SNew(SBorder).BorderImage(FAppStyle::GetBrush("ToolPanel.GroupBorder")).Padding(10)
		[
			SNew(SVerticalBox)
			+ SVerticalBox::Slot().AutoHeight()
			[
				SNew(STextBlock).Text(this, &SHotUpdateVersionManagementPanel::GetSelectionText).AutoWrapText(true)
			]
			+ SVerticalBox::Slot().AutoHeight().Padding(0, 6)
			[
				SNew(STextBlock).Text(this, &SHotUpdateVersionManagementPanel::GetChainText).AutoWrapText(true)
				.ColorAndOpacity_Lambda([this]() -> FSlateColor
				{
					return SelectedVersion.IsValid() && !TreeModel->GetChain(SelectedVersion->VersionString, SelectedVersion->Platform).IsComplete()
						? FSlateColor(FLinearColor(0.9f, 0.65f, 0.3f)) : FSlateColor::UseSubduedForeground();
				})
			]
			+ SVerticalBox::Slot().AutoHeight()
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot().AutoWidth()
				[
					SNew(SButton).Text(LOCTEXT("OpenDirectory", "打开目录"))
					.IsEnabled_Lambda([this]() { return SelectedVersion.IsValid(); })
					.OnClicked(this, &SHotUpdateVersionManagementPanel::OnOpenSelectedDirectory)
				]
				+ SHorizontalBox::Slot().AutoWidth().Padding(8, 0)
				[
					SNew(SButton).Text(LOCTEXT("CreatePatch", "基于此版本制作热更"))
					.ToolTipText(LOCTEXT("CreatePatchTooltip", "打开更新版本页，并选择此版本为打包基准。需要该版本的资源清单。"))
					.IsEnabled(this, &SHotUpdateVersionManagementPanel::CanCreatePatch)
					.OnClicked(this, &SHotUpdateVersionManagementPanel::OnCreatePatchClicked)
				]
				+ SHorizontalBox::Slot().AutoWidth()
				[
					SNew(SButton).Text(LOCTEXT("Delete", "删除版本…"))
						.ToolTipText(LOCTEXT("DeleteSelectedTooltip", "删除当前选中的版本；删除基础包时如存在依赖热更，可选择连同热更一起删除"))
						.IsEnabled_Lambda([this]() { return SelectedVersion.IsValid(); })
						.OnClicked_Lambda([this]()
						{
							DeleteVersion(SelectedVersion);
							return FReply::Handled();
						})
				]
			]
		];
}

TSharedRef<SWidget> SHotUpdateVersionManagementPanel::CreateStatusBar()
{
	return SAssignNew(StatisticsText, STextBlock).ColorAndOpacity(FSlateColor::UseSubduedForeground());
}

TSharedRef<ITableRow> SHotUpdateVersionManagementPanel::OnGenerateVersionListRow(
	TSharedPtr<FHotUpdateVersionTreeItem> Item, const TSharedRef<STableViewBase>& OwnerTable)
{
	return SNew(SHotUpdateVersionTreeRow, OwnerTable).Item(Item).OwnerPanel(SharedThis(this));
}

void SHotUpdateVersionManagementPanel::OnGetVersionChildren(TSharedPtr<FHotUpdateVersionTreeItem> Item,
	TArray<TSharedPtr<FHotUpdateVersionTreeItem>>& OutChildren) const
{
	OutChildren.Append(Item->VisibleChildren);
}

void SHotUpdateVersionManagementPanel::OnVersionListSelectionChanged(TSharedPtr<FHotUpdateVersionTreeItem> Item, ESelectInfo::Type SelectInfo)
{
	// 树在下一帧移除过滤掉的行时会发送 Direct 空选择，不能覆盖用户记住的版本。
	// 程序恢复选择时由 ApplyFilter 同步详情，只有用户输入需要更新持久化状态。
	if (!bUpdatingTreeView && SelectInfo != ESelectInfo::Direct)
	{
		SelectedVersion = Item.IsValid() ? Item->Version : nullptr;
		FString StoredKey = SelectedVersion.IsValid() ? SelectedVersion->VersionString : FString();
		if (SelectedVersion.IsValid() && IsAllPlatforms())
		{
			StoredKey = FString::Printf(TEXT("%d|%s"), static_cast<int32>(SelectedVersion->Platform), *SelectedVersion->VersionString);
		}
		ViewStates.FindOrAdd(*SelectedPlatform).SelectedVersion = StoredKey;
		SaveViewStates();
	}
}

void SHotUpdateVersionManagementPanel::OnExpansionChanged(TSharedPtr<FHotUpdateVersionTreeItem> Item, bool bExpanded)
{
	if (!bUpdatingTreeView && SearchText.IsEmpty())
	{
		FPlatformViewState& State = ViewStates.FindOrAdd(*SelectedPlatform);
		if (bExpanded)
		{
			State.ExpandedRoots.Add(Item->GetKey());
		}
		else
		{
			State.ExpandedRoots.Remove(Item->GetKey());
		}
		SaveViewStates();
	}
}

void SHotUpdateVersionManagementPanel::OnSearchTextChanged(const FText& Text)
{
	SearchText = Text.ToString().TrimStartAndEnd();
	ApplyFilter();
}

void SHotUpdateVersionManagementPanel::ApplyFilter()
{
	TGuardValue<bool> UpdatingGuard(bUpdatingTreeView, true);
	FPlatformViewState& State = ViewStates.FindOrAdd(*SelectedPlatform);
	VersionTreeView->ClearSelection();
	VersionTreeView->ClearExpandedItems();
	TreeModel->ApplyFilter(SearchText);
	for (const TSharedPtr<FHotUpdateVersionTreeItem>& Root : TreeModel->VisibleRoots)
	{
		VersionTreeView->SetItemExpansion(Root, !SearchText.IsEmpty() || State.ExpandedRoots.Contains(Root->GetKey()));
	}
	SelectedVersion.Reset();
	const TSharedPtr<FHotUpdateVersionTreeItem> PreviousItem = FindRememberedVersionItem(State.SelectedVersion);
	if (PreviousItem.IsValid() && TreeModel->IsVisible(PreviousItem))
	{
		SelectedVersion = PreviousItem->Version;
		VersionTreeView->SetSelection(PreviousItem, ESelectInfo::Direct);
	}
	VersionTreeView->RequestTreeRefresh();
	UpdateStatistics();
}

FReply SHotUpdateVersionManagementPanel::SetAllExpanded(bool bExpanded)
{
	for (const TSharedPtr<FHotUpdateVersionTreeItem>& Root : TreeModel->VisibleRoots)
	{
		VersionTreeView->SetItemExpansion(Root, bExpanded);
	}
	return FReply::Handled();
}

void SHotUpdateVersionManagementPanel::LoadViewStates()
{
	if (!GConfig)
	{
		return;
	}
	for (const TSharedPtr<EHotUpdatePlatform>& Platform : PlatformOptions)
	{
		FPlatformViewState& State = ViewStates.FindOrAdd(*Platform);
		const FString Section = TEXT("HotUpdate.VersionManagement.") + GetPlatformSectionSuffix(*Platform);
		GConfig->GetBool(*Section, TEXT("Initialized"), State.bInitialized, GEditorPerProjectIni);
		GConfig->GetString(*Section, TEXT("SelectedVersion"), State.SelectedVersion, GEditorPerProjectIni);
		TArray<FString> Expanded;
		GConfig->GetArray(*Section, TEXT("ExpandedRoots"), Expanded, GEditorPerProjectIni);
		for (const FString& Key : Expanded)
		{
			State.ExpandedRoots.Add(Key);
		}
	}
}

void SHotUpdateVersionManagementPanel::SaveViewStates() const
{
	if (!GConfig)
	{
		return;
	}
	for (const auto& Pair : ViewStates)
	{
		const FString Section = TEXT("HotUpdate.VersionManagement.") + GetPlatformSectionSuffix(Pair.Key);
		GConfig->SetBool(*Section, TEXT("Initialized"), Pair.Value.bInitialized, GEditorPerProjectIni);
		GConfig->SetString(*Section, TEXT("SelectedVersion"), *Pair.Value.SelectedVersion, GEditorPerProjectIni);
		GConfig->SetArray(*Section, TEXT("ExpandedRoots"), Pair.Value.ExpandedRoots.Array(), GEditorPerProjectIni);
	}
}

TSharedRef<SWidget> SHotUpdateVersionManagementPanel::GeneratePlatformComboBoxItem(TSharedPtr<EHotUpdatePlatform> Item)
{
	return SNew(STextBlock).Text(IsAllPlatformsValue(*Item)
		? LOCTEXT("AllPlatforms", "所有平台")
		: FText::FromString(HotUpdateUtils::GetPlatformString(*Item)));
}

void SHotUpdateVersionManagementPanel::OnPlatformSelected(TSharedPtr<EHotUpdatePlatform> Item, ESelectInfo::Type SelectInfo)
{
	if (Item.IsValid())
	{
		SelectedPlatform = Item;
		RefreshVersionList();
	}
}

FText SHotUpdateVersionManagementPanel::GetSelectedPlatformText() const
{
	if (IsAllPlatforms())
	{
		return LOCTEXT("AllPlatforms", "所有平台");
	}
	return FText::FromString(HotUpdateUtils::GetPlatformString(*SelectedPlatform));
}

FReply SHotUpdateVersionManagementPanel::OnRefreshClicked()
{
	RefreshVersionList();
	return FReply::Handled();
}

void SHotUpdateVersionManagementPanel::RefreshVersionList()
{
	if (!SelectedPlatform.IsValid())
	{
		return;
	}
	VersionManager.ReloadRegistry();
	if (IsAllPlatforms())
	{
		TArray<FHotUpdateVersionSelectItem> AllVersions;
		for (EHotUpdatePlatform Platform : { EHotUpdatePlatform::Windows, EHotUpdatePlatform::Android, EHotUpdatePlatform::IOS, EHotUpdatePlatform::Linux })
		{
			AllVersions.Append(VersionManager.GetSelectableVersions(Platform));
		}
		TreeModel->Rebuild(AllVersions);
	}
	else
	{
		TreeModel->Rebuild(VersionManager.GetSelectableVersions(*SelectedPlatform));
	}
	FPlatformViewState& State = ViewStates.FindOrAdd(*SelectedPlatform);
	if (!State.bInitialized && !TreeModel->Roots.IsEmpty())
	{
		State.ExpandedRoots.Add(TreeModel->Roots[0]->GetKey());
		State.bInitialized = true;
		SaveViewStates();
	}
	if (!State.SelectedVersion.IsEmpty() && !FindRememberedVersionItem(State.SelectedVersion).IsValid())
	{
		State.SelectedVersion.Empty();
	}
	ApplyFilter();
}

bool SHotUpdateVersionManagementPanel::IsAllPlatforms() const
{
	return SelectedPlatform.IsValid() && IsAllPlatformsValue(*SelectedPlatform);
}

TSharedPtr<FHotUpdateVersionTreeItem> SHotUpdateVersionManagementPanel::FindRememberedVersionItem(const FString& StoredKey) const
{
	if (StoredKey.IsEmpty() || !SelectedPlatform.IsValid())
	{
		return nullptr;
	}
	if (!IsAllPlatforms())
	{
		return TreeModel->FindVersion(StoredKey, *SelectedPlatform);
	}
	FString PlatformPart, VersionPart;
	if (StoredKey.Split(TEXT("|"), &PlatformPart, &VersionPart))
	{
		return TreeModel->FindVersion(VersionPart, static_cast<EHotUpdatePlatform>(FCString::Atoi(*PlatformPart)));
	}
	return nullptr;
}

FText SHotUpdateVersionManagementPanel::GetSelectionText() const
{
	if (!SelectedVersion.IsValid())
	{
		return LOCTEXT("SelectVersionHint", "选择版本，查看构建基准链和可用操作。");
	}
	return FText::Format(LOCTEXT("SelectionDetails", "已选：{0} · {1} · {2}"),
		FText::FromString(SelectedVersion->VersionString),
		SelectedVersion->PackageKind == EHotUpdatePackageKind::Base ? LOCTEXT("BasePackage", "基础包") : LOCTEXT("PatchPackage", "热更包"),
		FText::FromString(HotUpdateUtils::GetPlatformString(SelectedVersion->Platform)));
}

FText SHotUpdateVersionManagementPanel::GetChainText() const
{
	if (!SelectedVersion.IsValid())
	{
		return FText::GetEmpty();
	}
	const FHotUpdateVersionChain Chain = TreeModel->GetChain(SelectedVersion->VersionString, SelectedVersion->Platform);
	FString ChainText = FString::Join(Chain.Versions, TEXT(" → "));
	if (Chain.bCycle)
	{
		ChainText = LOCTEXT("CycleWarning", "[循环引用] → ").ToString() + ChainText;
	}
	else if (Chain.bMissingVersion)
	{
		ChainText = FText::Format(LOCTEXT("MissingBaseline", "[缺失基准：{0}] → "),
			Chain.MissingVersion.IsEmpty() ? LOCTEXT("Unspecified", "未指定") : FText::FromString(Chain.MissingVersion)).ToString() + ChainText;
	}
	return FText::Format(LOCTEXT("BaselineChain", "构建基准链：{0}"), FText::FromString(ChainText));
}

FString SHotUpdateVersionManagementPanel::GetVersionDirectory(const FHotUpdateVersionSelectItem& VersionItem) const
{
	// 资源清单可能保存在自定义输出目录或旧布局，优先定位实际清单所在目录。
	const FString ManifestDirectory = FPaths::GetPath(VersionItem.FileManifestPath);
	if (!ManifestDirectory.IsEmpty() && IFileManager::Get().DirectoryExists(*ManifestDirectory))
	{
		return FPaths::ConvertRelativePathToFull(ManifestDirectory);
	}
	return FPaths::ConvertRelativePathToFull(FHotUpdateVersionManager::GetVersionDir(VersionItem.VersionString, VersionItem.Platform));
}

void SHotUpdateVersionManagementPanel::OpenVersionDirectory(TSharedPtr<FHotUpdateVersionSelectItem> VersionItem) const
{
	if (VersionItem.IsValid())
	{
		const FString Directory = GetVersionDirectory(*VersionItem);
		if (IFileManager::Get().DirectoryExists(*Directory))
		{
			FPlatformProcess::ExploreFolder(*Directory);
		}
		else
		{
			FHotUpdateNotificationHelper::ShowErrorNotification(LOCTEXT("DirectoryMissing", "版本目录不存在"));
		}
	}
}

FReply SHotUpdateVersionManagementPanel::OnOpenSelectedDirectory()
{
	OpenVersionDirectory(SelectedVersion);
	return FReply::Handled();
}

bool SHotUpdateVersionManagementPanel::CanCreatePatch() const
{
	return OnCreatePatch.IsBound() && SelectedVersion.IsValid() && FPaths::FileExists(SelectedVersion->FileManifestPath);
}

FReply SHotUpdateVersionManagementPanel::OnCreatePatchClicked()
{
	if (CanCreatePatch())
	{
		OnCreatePatch.Execute(*SelectedVersion, SelectedVersion->Platform);
	}
	return FReply::Handled();
}

TSharedRef<SWidget> SHotUpdateVersionManagementPanel::CreateVersionMenu(TSharedPtr<FHotUpdateVersionSelectItem> VersionItem)
{
	FMenuBuilder MenuBuilder(true, nullptr);
	MenuBuilder.AddMenuEntry(LOCTEXT("OpenDirectory", "打开目录"), FText::GetEmpty(), FSlateIcon(),
		FUIAction(FExecuteAction::CreateSP(this, &SHotUpdateVersionManagementPanel::OpenVersionDirectory, VersionItem)));
	MenuBuilder.AddMenuEntry(LOCTEXT("CopyVersion", "复制版本号"), FText::GetEmpty(), FSlateIcon(),
		FUIAction(FExecuteAction::CreateLambda([VersionItem]() { FPlatformApplicationMisc::ClipboardCopy(*VersionItem->VersionString); })));
	MenuBuilder.AddMenuSeparator();
	MenuBuilder.AddMenuEntry(LOCTEXT("Delete", "删除版本…"),
		LOCTEXT("DeleteTooltip", "移除版本注册并删除版本文件夹"), FSlateIcon(),
		FUIAction(FExecuteAction::CreateSP(this, &SHotUpdateVersionManagementPanel::DeleteVersion, VersionItem)));
	return MenuBuilder.MakeWidget();
}

void SHotUpdateVersionManagementPanel::DeleteVersion(TSharedPtr<FHotUpdateVersionSelectItem> VersionItem)
{
	if (!VersionItem.IsValid() || !SelectedPlatform.IsValid())
	{
		return;
	}

	// 删除始终以版本项自身所属平台为准，避免“所有平台”视图下误删其他平台同名版本。
	const EHotUpdatePlatform TargetPlatform = VersionItem->Platform;

	// 显示确认对话框（基础包可选择连同依赖热更一起删除，默认不勾选）
	VersionManager.ReloadRegistry();
	FHotUpdateVersionTreeModel DependencyModel;
	DependencyModel.Rebuild(VersionManager.GetSelectableVersions(TargetPlatform));
	const TArray<FString> DependentVersions = DependencyModel.GetDependentVersions(VersionItem->VersionString, TargetPlatform);
	bool bDeleteDependents = false;
	if (!ShowDeleteConfirmationDialog(VersionItem->VersionString, TargetPlatform,
		VersionItem->PackageKind == EHotUpdatePackageKind::Base, DependentVersions, bDeleteDependents))
	{
		return;
	}

	const TArray<FString> VersionsToDelete = DependencyModel.GetVersionsToDelete(
		VersionItem->VersionString, TargetPlatform, bDeleteDependents);
	if (VersionsToDelete.IsEmpty() || !VersionManager.UnregisterVersions(VersionsToDelete, TargetPlatform))
	{
		FHotUpdateNotificationHelper::ShowErrorNotification(
			LOCTEXT("DeleteFailed", "删除版本失败")
		);
		return;
	}

	// 删除版本文件夹（同时清理尚未迁移的旧目录及带纹理格式后缀的平台目录）
	for (const FString& DeletedVersion : VersionsToDelete)
	{
		const FString VersionDir = FHotUpdateVersionManager::GetVersionDir(DeletedVersion, TargetPlatform);
		DeleteVersionDirectory(VersionDir, DeletedVersion);
		const FString LegacyVersionDir = HotUpdateUtils::GetLegacyVersionRootDir() / DeletedVersion
			/ HotUpdateUtils::GetPlatformString(TargetPlatform);
		if (!LegacyVersionDir.Equals(VersionDir, ESearchCase::IgnoreCase))
		{
			DeleteVersionDirectory(LegacyVersionDir, DeletedVersion);
		}

		// 基础包 Android 目录可能带纹理格式后缀（如 Android_ASTC），只清理位于版本根目录正下方的清单目录，避免误删自定义输出目录
		const TSharedPtr<FHotUpdateVersionTreeItem> DeletedItem = DependencyModel.FindVersion(DeletedVersion, TargetPlatform);
		if (DeletedItem.IsValid() && !DeletedItem->Version->FileManifestPath.IsEmpty())
		{
			const FString ManifestDir = FPaths::ConvertRelativePathToFull(FPaths::GetPath(DeletedItem->Version->FileManifestPath));
			const FString VersionParentDir = FPaths::GetPath(ManifestDir);
			const FString StandardRoot = FPaths::ConvertRelativePathToFull(FHotUpdateVersionManager::GetVersionRootDir() / DeletedVersion);
			const FString LegacyRoot = FPaths::ConvertRelativePathToFull(HotUpdateUtils::GetLegacyVersionRootDir() / DeletedVersion);
			if ((VersionParentDir.Equals(StandardRoot, ESearchCase::IgnoreCase)
					|| VersionParentDir.Equals(LegacyRoot, ESearchCase::IgnoreCase))
				&& !ManifestDir.Equals(FPaths::ConvertRelativePathToFull(VersionDir), ESearchCase::IgnoreCase)
				&& !ManifestDir.Equals(FPaths::ConvertRelativePathToFull(LegacyVersionDir), ESearchCase::IgnoreCase))
			{
				DeleteVersionDirectory(ManifestDir, DeletedVersion);
			}
		}
	}

	// 刷新列表（并同步其他标签的版本下拉框）
	RefreshVersionList();
	SHotUpdateMainWindow::NotifyVersionHistoryChanged();

	// 显示成功通知
	const FString SuccessMessage = VersionsToDelete.Num() > 1
		? FString::Printf(TEXT("基础包 '%s' 及 %d 个依赖热更包已删除（%s）"),
			*VersionItem->VersionString, VersionsToDelete.Num() - 1, *HotUpdateUtils::GetPlatformString(TargetPlatform))
		: FString::Printf(TEXT("版本 '%s'（%s）已删除"),
			*VersionItem->VersionString, *HotUpdateUtils::GetPlatformString(TargetPlatform));
	FHotUpdateNotificationHelper::ShowNotification(
		FText::FromString(SuccessMessage),
		SNotificationItem::CS_Success
	);
}

void SHotUpdateVersionManagementPanel::DeleteVersionDirectory(const FString& PlatformDir, const FString& VersionString)
{
	IPlatformFile& PlatformFile = IPlatformFile::GetPlatformPhysical();

	// 删除平台目录（如 Saved/HotUpdateBuild/Versions/1.0.0/Windows/）
	if (PlatformFile.DirectoryExists(*PlatformDir))
	{
		if (PlatformFile.DeleteDirectoryRecursively(*PlatformDir))
		{
			UE_LOG(LogHotUpdateEditor, Log, TEXT("已删除版本目录: %s"), *PlatformDir);
		}
		else
		{
			UE_LOG(LogHotUpdateEditor, Warning, TEXT("删除版本目录失败: %s"), *PlatformDir);
		}
	}

	// 检查版本根目录是否为空，若为空则一并删除（如 Saved/HotUpdateBuild/Versions/1.0.0/）
	FString VersionRootDir = FPaths::GetPath(PlatformDir);
	if (PlatformFile.DirectoryExists(*VersionRootDir))
	{
		bool bIsEmpty = true;
		IFileManager::Get().IterateDirectory(*VersionRootDir, [&bIsEmpty](const TCHAR*, bool) -> bool
		{
			bIsEmpty = false;
			return false; // 找到第一个条目即停止
		});

		if (bIsEmpty)
		{
			PlatformFile.DeleteDirectory(*VersionRootDir);
			UE_LOG(LogHotUpdateEditor, Log, TEXT("已删除空版本根目录: %s"), *VersionRootDir);
		}
	}
}

bool SHotUpdateVersionManagementPanel::ShowDeleteConfirmationDialog(const FString& VersionString, EHotUpdatePlatform Platform,
	bool bIsBasePackage, const TArray<FString>& DependentVersions, bool& bOutDeleteDependents)
{
	bOutDeleteDependents = false;
	const FString PlatformText = HotUpdateUtils::GetPlatformString(Platform);

	if (bIsBasePackage && !DependentVersions.IsEmpty())
	{
		const TSharedPtr<bool> bConfirmed = MakeShared<bool>(false);
		const TSharedPtr<bool> bCascadeChecked = MakeShared<bool>(false);

		TSharedRef<SWindow> DialogWindow = SNew(SWindow)
			.Title(FText::Format(LOCTEXT("DeleteBaseWindowTitle", "删除基础包 {0}"), FText::FromString(VersionString)))
			.ClientSize(FVector2D(560.0f, 480.0f))
			.SupportsMinimize(false)
			.SupportsMaximize(false)
			.SizingRule(ESizingRule::FixedSize);

		TSharedRef<SVerticalBox> DependentListBox = SNew(SVerticalBox);
		for (const FString& DependentVersion : DependentVersions)
		{
			DependentListBox->AddSlot().AutoHeight().Padding(8, 3)
			[
				SNew(STextBlock).Text(FText::FromString(DependentVersion))
			];
		}

		DialogWindow->SetContent(
			SNew(SBorder).BorderImage(FAppStyle::GetBrush("ToolPanel.GroupBorder")).Padding(16)
			[
				SNew(SVerticalBox)
				+ SVerticalBox::Slot().AutoHeight()
				[
					SNew(STextBlock).AutoWrapText(true)
					.Text(FText::Format(LOCTEXT("DeleteBaseDependentSummary", "{0} 平台的基础包 '{1}' 被以下 {2} 个热更包直接或间接依赖："),
						FText::FromString(PlatformText), FText::FromString(VersionString), FText::AsNumber(DependentVersions.Num())))
				]
				+ SVerticalBox::Slot().AutoHeight().Padding(0, 8)
				[
					SNew(SBorder).BorderImage(FAppStyle::GetBrush("ToolPanel.DarkGroupBorder")).Padding(4)
					[
						SNew(SBox).HeightOverride(160.0f)
						[
							SNew(SScrollBox)
							+ SScrollBox::Slot()
							[
								DependentListBox
							]
						]
					]
				]
				+ SVerticalBox::Slot().AutoHeight().Padding(0, 4)
				[
					SNew(SCheckBox)
					.IsChecked_Lambda([bCascadeChecked]() -> ECheckBoxState
					{
						return *bCascadeChecked ? ECheckBoxState::Checked : ECheckBoxState::Unchecked;
					})
					.OnCheckStateChanged_Lambda([bCascadeChecked](ECheckBoxState NewState)
					{
						*bCascadeChecked = (NewState == ECheckBoxState::Checked);
					})
					[
						SNew(STextBlock)
						.Text(FText::Format(LOCTEXT("CascadeDeleteOption", "同时删除上述依赖的热更包（共 {0} 个）"),
							FText::AsNumber(DependentVersions.Num())))
					]
				]
				+ SVerticalBox::Slot().AutoHeight().Padding(24, 2, 0, 6)
				[
					SNew(STextBlock).AutoWrapText(true).Font(FAppStyle::GetFontStyle("SmallFont"))
					.ColorAndOpacity(FSlateColor::UseSubduedForeground())
					.Text_Lambda([bCascadeChecked]()
					{
						return *bCascadeChecked
							? LOCTEXT("CascadeHintChecked", "基础包和上述热更包将一起删除。")
							: LOCTEXT("CascadeHintUnchecked", "默认仅删除基础包；热更包会保留并移入「未找到基准版本」分组。");
					})
				]
				+ SVerticalBox::Slot().AutoHeight()
				[
					SNew(STextBlock).AutoWrapText(true)
					.Text(FText::Format(LOCTEXT("DeleteBaseScopeWarning", "只影响 {0} 平台，不影响其他平台同名版本。将移除对应注册并删除版本文件夹，不可恢复。"),
						FText::FromString(PlatformText)))
				]
				+ SVerticalBox::Slot().AutoHeight().Padding(0, 14, 0, 0)
				[
					SNew(SHorizontalBox)
					+ SHorizontalBox::Slot().FillWidth(1.0f)
					[
						SNullWidget::NullWidget
					]
					+ SHorizontalBox::Slot().AutoWidth().Padding(0, 0, 8, 0)
					[
						SNew(SButton).Text(LOCTEXT("Cancel", "取消"))
						.OnClicked_Lambda([bConfirmed, DialogWindow]()
						{
							*bConfirmed = false;
							DialogWindow->RequestDestroyWindow();
							return FReply::Handled();
						})
					]
					+ SHorizontalBox::Slot().AutoWidth()
					[
						SNew(SButton)
						.Text_Lambda([bCascadeChecked, DependentVersions]() -> FText
						{
							return *bCascadeChecked
								? FText::Format(LOCTEXT("DeleteBaseAndPatchesButton", "删除基础包和 {0} 个热更包"), FText::AsNumber(DependentVersions.Num()))
								: LOCTEXT("DeleteBaseOnlyButton", "仅删除基础包");
						})
						.OnClicked_Lambda([bConfirmed, DialogWindow]()
						{
							*bConfirmed = true;
							DialogWindow->RequestDestroyWindow();
							return FReply::Handled();
						})
					]
				]
			]
		);

		FSlateApplication::Get().AddModalWindow(DialogWindow, SharedThis(this));
		bOutDeleteDependents = *bConfirmed && *bCascadeChecked;
		return *bConfirmed;
	}

	FString DialogMessage;
	if (!DependentVersions.IsEmpty())
	{
		const int32 MaxListed = 20;
		TArray<FString> Listed(DependentVersions.GetData(), FMath::Min(DependentVersions.Num(), MaxListed));
		FString DependencyList = FString::Join(Listed, TEXT("\n"));
		if (DependentVersions.Num() > MaxListed)
		{
			DependencyList += FString::Printf(TEXT("\n…等共 %d 个版本"), DependentVersions.Num());
		}
		DialogMessage = FString::Printf(
			TEXT("警告：%s 平台有 %d 个版本直接或间接依赖版本 '%s'：\n\n%s\n\n删除后这些版本将失去构建基准并移入异常分组（不会连带删除，也不影响其他平台）。\n\n确定仍要删除版本 '%s'（%s）吗？"),
			*PlatformText, DependentVersions.Num(), *VersionString, *DependencyList, *VersionString, *PlatformText);
	}
	else
	{
		DialogMessage = FString::Printf(TEXT("确定要删除 %s 平台的版本 '%s' 吗？（不影响其他平台）"), *PlatformText, *VersionString);
	}
	DialogMessage += TEXT("\n\n此操作将移除该平台对应的注册表条目并删除版本文件夹，不可恢复。");

	const EAppReturnType::Type ReturnType = FMessageDialog::Open(EAppMsgType::YesNo, FText::FromString(DialogMessage));
	return ReturnType == EAppReturnType::Yes;
}

void SHotUpdateVersionManagementPanel::UpdateStatistics()
{
	if (StatisticsText.IsValid())
	{
		FText Text = FText::Format(LOCTEXT("VersionStatistics", "基础包 {0} 个 · 热更包 {1} 个"),
			FText::AsNumber(TreeModel->BaseCount), FText::AsNumber(TreeModel->PatchCount));
		if (!SearchText.IsEmpty())
		{
			Text = FText::Format(LOCTEXT("FilteredStatistics", "{0} · 筛选后显示 {1} 个版本（含所属基础包）"),
				Text, FText::AsNumber(TreeModel->VisibleVersionCount));
		}
		StatisticsText->SetText(Text);
	}
}

#undef LOCTEXT_NAMESPACE
