// Copyright czm. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "HotUpdateReleaseOrganizer.h"
#include "HotUpdateVersionManager.h"
#include "Widgets/SCompoundWidget.h"
#include "Widgets/Input/SComboBox.h"

class SEditableTextBox;
class STextBlock;

class HOTUPDATEEDITOR_API SHotUpdateReleaseOrganizationPanel : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SHotUpdateReleaseOrganizationPanel) {}
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);

private:
	void RefreshVersions();
	TSharedRef<SWidget> MakePlatformItem(TSharedPtr<EHotUpdatePlatform> Item) const;
	TSharedRef<SWidget> MakeVersionItem(TSharedPtr<FHotUpdateVersionSelectItem> Item) const;
	FText GetPlatformText() const;
	FText GetVersionText() const;
	FReply BrowseOutputDirectory();
	FReply Generate(EHotUpdateReleaseLayout Layout);
	bool CanOrganize() const { return !bIsOrganizing; }

	FHotUpdateVersionManager VersionManager;
	EHotUpdatePlatform SelectedPlatform = EHotUpdatePlatform::Windows;
	TArray<TSharedPtr<EHotUpdatePlatform>> PlatformOptions;
	TArray<TSharedPtr<FHotUpdateVersionSelectItem>> VersionOptions;
	TSharedPtr<EHotUpdatePlatform> SelectedPlatformItem;
	TSharedPtr<FHotUpdateVersionSelectItem> SelectedVersion;
	TSharedPtr<SComboBox<TSharedPtr<FHotUpdateVersionSelectItem>>> VersionComboBox;
	TSharedPtr<SEditableTextBox> OutputTextBox;
	TSharedPtr<STextBlock> StatusText;
	FString OutputDirectory;
	bool bAllowRollback = false;
	bool bIsOrganizing = false;
};
