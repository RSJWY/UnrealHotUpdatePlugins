// Copyright czm. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "HotUpdateEditorTypes.h"

/** 第一层是基础包，第二层包含归属于它的所有热更；空 Version 表示基准异常分组。 */
struct FHotUpdateVersionTreeItem
{
	TSharedPtr<FHotUpdateVersionSelectItem> Version;
	TArray<TSharedPtr<FHotUpdateVersionTreeItem>> Children;
	TArray<TSharedPtr<FHotUpdateVersionTreeItem>> VisibleChildren;

	FString GetKey() const;
};

struct FHotUpdateVersionChain
{
	/** 从最早的已知基准到当前版本。 */
	TArray<FString> Versions;
	FString MissingVersion;
	bool bMissingVersion = false;
	bool bCycle = false;

	bool IsComplete() const { return !bMissingVersion && !bCycle; }
};

/** 不访问注册表或磁盘，供版本管理面板和自动化测试使用。 */
class FHotUpdateVersionTreeModel
{
public:
	void Rebuild(const TArray<FHotUpdateVersionSelectItem>& Versions);
	void ApplyFilter(const FString& SearchText);
	static FString MakeVersionKey(const FString& VersionString, EHotUpdatePlatform Platform);
	FHotUpdateVersionChain GetChain(const FString& VersionString, EHotUpdatePlatform Platform = EHotUpdatePlatform::Windows) const;
	/** 获取同平台内直接或间接以该版本为构建基准的其他版本（按版本号排序）。 */
	TArray<FString> GetDependentVersions(const FString& VersionString, EHotUpdatePlatform Platform = EHotUpdatePlatform::Windows) const;
	/** 获取删除时的版本号列表：目标版本在前；勾选连带删除时追加其所有依赖版本（仅同平台）。目标不存在时返回空数组。 */
	TArray<FString> GetVersionsToDelete(const FString& VersionString, EHotUpdatePlatform Platform = EHotUpdatePlatform::Windows, bool bIncludeDependents = false) const;
	TSharedPtr<FHotUpdateVersionTreeItem> FindVersion(const FString& VersionString, EHotUpdatePlatform Platform = EHotUpdatePlatform::Windows) const;
	bool IsVisible(const TSharedPtr<FHotUpdateVersionTreeItem>& Item) const;

	TArray<TSharedPtr<FHotUpdateVersionTreeItem>> Roots;
	TArray<TSharedPtr<FHotUpdateVersionTreeItem>> VisibleRoots;
	int32 BaseCount = 0;
	int32 PatchCount = 0;
	int32 VisibleVersionCount = 0;

private:
	TMap<FString, TSharedPtr<FHotUpdateVersionTreeItem>> ItemsByVersion;
};
