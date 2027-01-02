// Copyright czm. All Rights Reserved.

#pragma once

#include "Build/HotUpdateBuildRequest.h"
#include "Snapshot/SourceSnapshotReader.h"

struct FHotUpdateContainerInfo;

/** 不含本机路径。直接构建关系与客户端首包身份不能相互覆盖。 */
struct FHotUpdatePatchIdentity
{
	FString TargetVersion;
	FString ParentVersion;
	FString RootBaseVersion;
	EHotUpdateBuildPlatform Platform = EHotUpdateBuildPlatform::Windows;
	EHotUpdateBuildContainerMode AssetFormat = EHotUpdateBuildContainerMode::ProjectDefault; // 旧清单缺失时为未知
	EHotUpdateBuildContainerMode RequestedMode = EHotUpdateBuildContainerMode::ProjectDefault;

	const FString& GetRegistryBaseVersion() const { return ParentVersion; }
	const FString& GetManifestBaseVersion() const { return RootBaseVersion; } // manifest 和 filemanifest
	const FString& GetNewContainerOriginVersion() const { return TargetVersion; }

	/** 仅在差异包含 UE 包时阻断。纯 UFS 可用 Pak，但不能改写链上的资产格式。 */
	bool HasFormatMismatch() const
	{
		return AssetFormat != EHotUpdateBuildContainerMode::ProjectDefault && AssetFormat != RequestedMode;
	}
};

struct HOTUPDATECORE_API FHotUpdatePatchBaseline
{
	bool bSuccess = false;
	TArray<FHotUpdateDiagnostic> Diagnostics;
	FHotUpdatePatchIdentity Identity;
	FHotUpdateSnapshotReadResult Source; // 同一次读取的源记录、容器、原文哈希和可选历史
	FString FileManifestPath; // 仅供本机定位，不参与可移植摘要

	/** 只继承可下载的 Patch 容器，保留原顺序、来源和所有伴随文件。 */
	TArray<FHotUpdateContainerInfo> GetInheritedContainers() const;
};

class HOTUPDATECORE_API FHotUpdatePatchBaselineResolver
{
public:
	/** 只读解析；显式 BaselineFile 不重映射、不回退。后续分析只消费返回值，不再访问注册表。 */
	static FHotUpdatePatchBaseline Resolve(const FHotUpdateBuildRequest& Request,
		const FHotUpdateBuildPaths& Paths = FHotUpdateBuildPaths());
};
