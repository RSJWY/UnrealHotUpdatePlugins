// Copyright czm. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Widgets/SCompoundWidget.h"
#include "Widgets/Input/SComboBox.h"
#include "HotUpdateEditorTypes.h"
#include "HotUpdateVersionManager.h"

template<typename ItemType> class STreeView;
class ITableRow;
class STableViewBase;
struct FHotUpdateVersionTreeItem;
class FHotUpdateVersionTreeModel;

DECLARE_DELEGATE_TwoParams(FOnHotUpdateVersionRequested, const FHotUpdateVersionSelectItem&, EHotUpdatePlatform);

/**
 * 版本管理面板
 * 按基础包分组，展示热更的直接基准和完整构建链
 */
class HOTUPDATEEDITOR_API SHotUpdateVersionManagementPanel : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SHotUpdateVersionManagementPanel) {}
		SLATE_ARGUMENT(TSharedPtr<SWindow>, ParentWindow)
		SLATE_EVENT(FOnHotUpdateVersionRequested, OnCreatePatch)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);
	virtual ~SHotUpdateVersionManagementPanel() override;

	/** 刷新版本列表 */
	void RefreshVersionList();

	/** 删除指定版本 */
	void DeleteVersion(TSharedPtr<FHotUpdateVersionSelectItem> VersionItem);
	TSharedRef<SWidget> CreateVersionMenu(TSharedPtr<FHotUpdateVersionSelectItem> VersionItem);

private:
	struct FPlatformViewState
	{
		TSet<FString> ExpandedRoots;
		FString SelectedVersion;
		bool bInitialized = false;
	};

	/** 创建工具栏 */
	TSharedRef<SWidget> CreateToolBar();

	/** 创建版本列表 */
	TSharedRef<SWidget> CreateVersionList();
	TSharedRef<SWidget> CreateSelectionDetails();

	/** 创建状态栏 */
	TSharedRef<SWidget> CreateStatusBar();

	/** 生成版本列表行 */
	TSharedRef<ITableRow> OnGenerateVersionListRow(TSharedPtr<FHotUpdateVersionTreeItem> InItem, const TSharedRef<STableViewBase>& OwnerTable);

	/** 版本列表选择变化 */
	void OnVersionListSelectionChanged(TSharedPtr<FHotUpdateVersionTreeItem> Item, ESelectInfo::Type SelectInfo);
	void OnGetVersionChildren(TSharedPtr<FHotUpdateVersionTreeItem> Item, TArray<TSharedPtr<FHotUpdateVersionTreeItem>>& OutChildren) const;
	void OnExpansionChanged(TSharedPtr<FHotUpdateVersionTreeItem> Item, bool bExpanded);
	void OnSearchTextChanged(const FText& Text);
	void ApplyFilter();
	FReply SetAllExpanded(bool bExpanded);
	void LoadViewStates();
	void SaveViewStates() const;
	FText GetSelectionText() const;
	FText GetChainText() const;
	FReply OnOpenSelectedDirectory();
	void OpenVersionDirectory(TSharedPtr<FHotUpdateVersionSelectItem> VersionItem) const;
	FString GetVersionDirectory(const FHotUpdateVersionSelectItem& VersionItem) const;
	bool CanCreatePatch() const;
	FReply OnCreatePatchClicked();

	/** 平台选择回调 */
	void OnPlatformSelected(TSharedPtr<EHotUpdatePlatform> InItem, ESelectInfo::Type SelectInfo);

	/** 生成平台下拉选项 */
	TSharedRef<SWidget> GeneratePlatformComboBoxItem(TSharedPtr<EHotUpdatePlatform> InItem);

	/** 获取当前选中的平台文本 */
	FText GetSelectedPlatformText() const;

	/** 刷新按钮回调 */
	FReply OnRefreshClicked();

	/** 删除版本文件夹 */
	void DeleteVersionDirectory(const FString& PlatformDir, const FString& VersionString);

	/** 显示删除确认对话框；基础包存在依赖热更时提供连带删除勾选框（默认不勾选） */
	bool ShowDeleteConfirmationDialog(const FString& VersionString, EHotUpdatePlatform Platform, bool bIsBasePackage,
		const TArray<FString>& DependentVersions, bool& bOutDeleteDependents);

	bool IsAllPlatforms() const;
	TSharedPtr<FHotUpdateVersionTreeItem> FindRememberedVersionItem(const FString& StoredKey) const;

	/** 更新统计信息 */
	void UpdateStatistics();

private:
	/** 版本管理器 */
	FHotUpdateVersionManager VersionManager;

	TSharedPtr<FHotUpdateVersionTreeModel> TreeModel;

	/** 版本列表视图 */
	TSharedPtr<STreeView<TSharedPtr<FHotUpdateVersionTreeItem>>> VersionTreeView;

	/** 平台选项列表 */
	TArray<TSharedPtr<EHotUpdatePlatform>> PlatformOptions;

	/** 当前选中的平台 */
	TSharedPtr<EHotUpdatePlatform> SelectedPlatform;

	/** 统计信息文本 */
	TSharedPtr<STextBlock> StatisticsText;

	/** 当前选中的版本 */
	TSharedPtr<FHotUpdateVersionSelectItem> SelectedVersion;
	TMap<EHotUpdatePlatform, FPlatformViewState> ViewStates;
	FString SearchText;
	bool bUpdatingTreeView = false;
	FOnHotUpdateVersionRequested OnCreatePatch;
};
