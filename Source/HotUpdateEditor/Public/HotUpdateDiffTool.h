// Copyright czm. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "HotUpdateEditorTypes.h"

/** 只读版本比较。与旧 Builder 共用 Core 的集合比较，四类展示不代表可以发布。 */
class HOTUPDATEEDITOR_API FHotUpdateDiffTool
{
public:

	/**
	 * 比较两个Manifest文件的差异
	 */
	FHotUpdateDiffReport CompareManifests(
		const FString& BaseManifestPath,
		const FString& TargetManifestPath) const;

	/**
	 * 获取资源类型图标名称
	 */
	static FName GetAssetIconName(const FString& AssetPath);

	/**
	 * 在版本目录中查找 filemanifest.json 文件路径
	 * 查找顺序：1) VersionDir/{平台目录}/filemanifest.json（Windows、Android、Android_ASTC、Android_ETC2、Android_DXT、IOS、Linux）
	 *           2) VersionDir/filemanifest.json
	 * 如果找不到 filemanifest.json，按同样顺序回退查找 manifest.json
	 * @param VersionDirectory 版本目录路径
	 * @return 找到的 manifest 文件路径，找不到返回空字符串
	 */
	static FString FindFileManifestPath(const FString& VersionDirectory);
};
