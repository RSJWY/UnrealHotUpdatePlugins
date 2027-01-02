// Copyright czm. All Rights Reserved.

#pragma once

#include "Dependencies/DependencyGraph.h"

enum class EHotUpdateDiffStatus : uint8 { Blocked, NoChanges, Ready, Compared };
enum class EHotUpdateMissingFact : uint8 { Unknown, OutOfScope, ConfirmedDeleted };

/** 由采集侧逐键核实；ConfirmedDeleted 表示确认仍在范围内且磁盘源已删除，不是查不到依赖。 */
struct FHotUpdateMissingEvidence
{
	EHotUpdateMissingFact Fact = EHotUpdateMissingFact::Unknown;
	FString Detail; // 排除规则、读取错误或核实依据
};

struct FHotUpdateDiffOptions
{
	TMap<FString, FHotUpdateMissingEvidence> Missing; // 只查询基准独有的规范键，未提供则不能推断删除
	const FHotUpdateDependencyGraph* CurrentGraph = nullptr; // 可复用同次采集的图，否则按 IncludeAll 构图
	const FHotUpdateDependencyGraph* BaseGraph = nullptr;
	bool bCookConditionsChanged = false; // 已知 Cook 输入变化，非源变更
	bool bHistoryOnly = false; // 仅旧四类投影；Deleted 只表示清单差集，Compared 不是预览通过
};

struct FHotUpdateSnapshotChange
{
	FString Key;
	EHotUpdateSourceKind Kind = EHotUpdateSourceKind::Package;
	FString OldHash;
	FString NewHash;
	int64 OldSize = 0;
	int64 NewSize = 0;
	FName Reason; // Added / HashChanged / Unchanged / DeletionUnsupported / ScopeChanged / IncompleteScan
	FString Detail;
	TArray<FHotUpdateInputReason> SelectionReasons; // 路径起点的直接规则
	bool bPathKnown = false; // 已知根自身的路径为空；未知不是根
	TArray<FHotUpdateDependencyEdge> Path; // 增改取本次，缺失取基准
};

struct FHotUpdateSnapshotDiff
{
	EHotUpdateDiffStatus Status = EHotUpdateDiffStatus::Blocked;
	TArray<FHotUpdateDiagnostic> Diagnostics;
	TArray<FHotUpdateSnapshotChange> Added;
	TArray<FHotUpdateSnapshotChange> Modified;
	TArray<FHotUpdateSnapshotChange> Unchanged;
	TArray<FHotUpdateSnapshotChange> Deleted;
	TArray<FHotUpdateSnapshotChange> OutOfScope;
	TArray<FHotUpdateSnapshotChange> Unknown;

	// 以下为独立的包键集合，不改变上述源分类。历史边未知不等于空边。
	TArray<FString> DependencyChanged;
	TArray<FString> DependencyUnknown;
	TArray<FString> CookReview; // 同哈希但需复核，不自动计入入包或 Cook
	int64 SourceBytesToPack = 0; // 增改项新源大小之和，不是压缩大小
	int64 SourceBytesDelta = 0;  // 增改差额减已确认删除；范围外和未知不抵扣
	int32 EstimatedCookPackages = 0; // 增改 UE 包数；03-C 另按策略展开 Cook 依赖
};

namespace HotUpdateDiff
{
	/** 只消费冻结值。默认预览会优先报告阻断诊断，不从范围摘要相同或历史缺失推断已删除。 */
	HOTUPDATECORE_API FHotUpdateSnapshotDiff CompareSnapshots(const FHotUpdateSourceSnapshot& Base,
		const FHotUpdateSourceSnapshot& Current, const FHotUpdateDiffOptions& Options = {});
}
