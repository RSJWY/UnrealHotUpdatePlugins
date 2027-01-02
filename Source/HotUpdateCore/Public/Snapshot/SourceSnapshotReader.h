// Copyright czm. All Rights Reserved.

#pragma once

#include "Misc/Guid.h"
#include "Snapshot/SourceSnapshot.h"
#include "Templates/SharedPointer.h"

struct FHotUpdateManifest;

enum class EHotUpdateSnapshotReadMode : uint8 { Compare, Build };

struct FHotUpdateSnapshotReadOptions
{
	EHotUpdateSnapshotReadMode Mode = EHotUpdateSnapshotReadMode::Compare;
	FString ExpectedVersion;  // 直接比较基准，不是原始首包版本；空表示未指定
	FString ExpectedPlatform; // version.platform；空表示未指定
	bool bReadExtension = true;
};

struct FHotUpdateSnapshotReadResult
{
	bool bSuccess = false;
	bool bUsedExtension = false;
	FHotUpdateSourceSnapshot Snapshot;
	TArray<FHotUpdateDiagnostic> Diagnostics;
	FString FileManifestHash; // 原文件字节的 SHA-1
	FString Platform;         // 缺失时为空，不把 Snapshot.Platform 的默认值当成已知平台
	FString AssetFormat;      // version.assetFormat 原值，未知时为空
	FString BaseVersion;      // 原始程序首包，无法确认时为空
	TMap<FString, int32> LegacyChunkIds; // 仅包含原文给出的 chunkId，不是 VerifiedChunk

	/** 保留 Runtime 的容器顺序、来源和附属文件。比较输入缺少容器或身份时为空。 */
	TSharedPtr<const FHotUpdateManifest> Manifest;
};

class HOTUPDATECORE_API FHotUpdateSourceSnapshotReader
{
public:
	/** 只读。主文件失败不返回部分条目；缺少有效扩展时历史依赖和选择原因未知。 */
	static FHotUpdateSnapshotReadResult Read(const FString& FileManifestPath,
		const FHotUpdateSnapshotReadOptions& Options = {});

	/** 仅用于隔离往返验证。调用者在返回的运行目录准备 filemanifest.json。 */
	static FString GetTestDirectory(const FGuid& RunId);

	/** 只新建该运行目录的 BuildInfo/SourceSnapshot.json，不接受任意输出路径。 */
	static bool WriteTestExtension(const FGuid& RunId, const FHotUpdateSourceSnapshot& Snapshot,
		FString& OutError);
};
