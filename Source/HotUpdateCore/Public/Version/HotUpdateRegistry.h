// Copyright czm. All Rights Reserved.

#pragma once

#include "Build/HotUpdateBuildOutcome.h"
#include "Misc/DateTime.h"

/** 编辑器本地表的值投影。BaseVersion 是直接基准，不是运行时清单的首包版本。 */
struct FHotUpdateRegistryRecord
{
	FString VersionString;
	EHotUpdateBuildKind Kind = EHotUpdateBuildKind::Base;
	FString BaseVersion;
	EHotUpdateBuildPlatform Platform = EHotUpdateBuildPlatform::Windows;
	FDateTime CreatedTime;
	FString FileManifestPath;
	FString UtocPath;
	int32 AssetCount = 0;
	int64 PackageSize = 0;
};

struct HOTUPDATECORE_API FHotUpdateRegistrySnapshot
{
	FString Digest; // 读到的实际表（含旧位置的区别）；不存在也是一个明确状态。
	TArray<FHotUpdateRegistryRecord> Records;
	bool bNeedsMigration = false;

	bool Contains(const FString& Version, EHotUpdateBuildPlatform Platform) const;

	// 保留未识别的 JSON 字段。准备候选时不回读可能已被其他进程修改的表。
	TArray<uint8> OriginalBytes;
};

struct FHotUpdateRegistryCandidate
{
	FString BasedOn;
	FString Digest;
	TArray<uint8> Bytes;
};

namespace HotUpdateRegistry
{
	/** 只读首个存在的注册表。损坏或不可读不可回退为空表。 */
	HOTUPDATECORE_API bool Read(const FHotUpdateBuildPaths& Paths, FHotUpdateRegistrySnapshot& Out,
		TArray<FHotUpdateDiagnostic>& Diagnostics);

	/** 保存到内存候选，不允许覆盖同版本同平台。 */
	HOTUPDATECORE_API bool Prepare(const FHotUpdateRegistrySnapshot& Original, const FHotUpdateRegistryRecord& Record,
		FHotUpdateRegistryCandidate& Out, TArray<FHotUpdateDiagnostic>& Diagnostics);

	/** 旧管理页专用：空移除集合仅执行路径迁移。 */
	HOTUPDATECORE_API bool PrepareMaintenance(const FHotUpdateRegistrySnapshot& Original,
		const TArray<FString>& RemoveVersions, EHotUpdateBuildPlatform Platform,
		FHotUpdateRegistryCandidate& Out, TArray<FHotUpdateDiagnostic>& Diagnostics);

	/** 同目录临时文件读回、核对原表、替换、再次解析。失败不能直接假定原表仍生效。 */
	HOTUPDATECORE_API bool Replace(const FHotUpdateBuildPaths& Paths, const FHotUpdateRegistrySnapshot& Original,
		const FHotUpdateRegistryCandidate& Candidate, FHotUpdateRegistrySnapshot& ReadBack,
		TArray<FHotUpdateDiagnostic>& Diagnostics);
}
