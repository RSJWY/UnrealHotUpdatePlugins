// Copyright czm. All Rights Reserved.

#pragma once

#include "Assets/ProjectInputCollector.h"

enum class EHotUpdateSourceKind : uint8 { Package, UFS };
enum class EHotUpdateSourceRelation : uint8 { Hard, Soft };

struct FHotUpdateSourceDependency
{
	FString TargetKey;
	EHotUpdateSourceRelation Relation = EHotUpdateSourceRelation::Hard;

	bool operator==(const FHotUpdateSourceDependency& Other) const
	{
		return Relation == Other.Relation && TargetKey.Equals(Other.TargetKey, ESearchCase::CaseSensitive);
	}
};

/** Key 是直接边的起点。只遍历的包也有完整的出边，但没有待打包文件记录。 */
struct FHotUpdateSourceNode
{
	FString Key;
	TArray<FHotUpdateSourceDependency> DirectDependencies;
	bool bDependenciesComplete = false;
};

struct FHotUpdateSourcePlacement
{
	// INDEX_NONE 表示未知，source=base/patch 不能证明任何一个 Chunk。
	int32 PlannedChunk = INDEX_NONE;
	int32 VerifiedChunk = INDEX_NONE;
};

struct FHotUpdateSourceEntry : FHotUpdateSourceNode
{
	EHotUpdateSourceKind Kind = EHotUpdateSourceKind::Package;
	FString SourceHash;
	int64 SourceBytes = -1;
	FString ClassPath; // 空表示未知
	// 只存直接根规则。已知且为空表示经引用扩展，所有引用方由直接边恢复。
	bool bSelectionKnown = false;
	TArray<FHotUpdateInputReason> SelectionReasons;
	FHotUpdateSourcePlacement Placement;
	FString LocalSourcePath; // 仅供当前机器执行时使用，不参与稳定序列或持久化
};

struct HOTUPDATECORE_API FHotUpdateSourceSnapshot
{
	FString Version;
	EHotUpdateBuildPlatform Platform = EHotUpdateBuildPlatform::Windows;
	EHotUpdateBuildTextureFormat TextureFormat = EHotUpdateBuildTextureFormat::Multi;
	EHotUpdateBuildContainerMode AssetFormat = EHotUpdateBuildContainerMode::ProjectDefault;
	FString ScopeDigest; // 有效规则和显式手选键，不含目录枚举或依赖扩展结果
	TArray<FHotUpdateSourceEntry> Entries;
	TArray<FHotUpdateSourceNode> TraversalOnly;
	TArray<FHotUpdateExcludedInput> Exclusions;
	EHotUpdateInputStatus Status = EHotUpdateInputStatus::Incomplete;
	TArray<FHotUpdateDiagnostic> Diagnostics;

	bool IsComplete() const { return FHotUpdateProjectInputs::IsCompleteStatus(Status); }

	/** 从规范记录中仅提取标记为 Explicit 的直接选择。路径规则不合法时返回空。 */
	FString ComputeScopeDigest(const FHotUpdateInputRules& Rules) const;

	/** 为已排序的快照生成可移植的比较输入，不是磁盘文件格式。未完成时无序列。 */
	TArray<uint8> MakeStableSequence() const;
};

struct FHotUpdateSnapshotControl
{
	int32 MaxConcurrency = 4; // 每批 1 到 8 个文件
	TFunction<bool()> IsCancelled; // 可由多个工作线程查询；取消后应持续返回 true

	bool Cancelled() const { return IsCancelled && IsCancelled(); }
};

class HOTUPDATECORE_API FHotUpdateSourceSnapshotBuilder
{
public:
	/** 同步等待本次文件任务结束；可在工作线程调用，只消费已经冻结的值和磁盘源文件。 */
	static FHotUpdateSourceSnapshot Build(const FHotUpdateBuildRequest& Request, const FHotUpdateProjectInputs& Inputs,
		const FHotUpdateSnapshotControl& Control = {});
};
