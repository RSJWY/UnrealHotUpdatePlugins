// Copyright czm. All Rights Reserved.

#pragma once

#include "Snapshot/SourceSnapshot.h"

/** Complete 仅表示扫描和关系已知，不表示引用均有提供方或已经落包。 */
enum class EHotUpdateDependencyState : uint8 { Incomplete, Unknown, Complete };
enum class EHotUpdateDependencyView : uint8 { Policy, Direct };
enum class EHotUpdateDependencyKind : uint8 { Project, Engine, Plugin, UFS, NonFile };
enum class EHotUpdateDependencySource : uint8
{
	Unknown, Entry, TraversalOnly, NonFile, Excluded,
	Missing,        // 快照中没有目标记录，或采集明确报告缺包。不是删除或首包缺失的证明。
	DiagnosticOnly  // 未完成采集留下的包事实，绝不是文件记录。
};

/** 以资源键索引的额外证据。调用方提供依据，不从路径、软引用或 Chunk 编号推断。 */
struct FHotUpdateDependencyEvidence
{
	TMap<FString, FString> StartupRoots;
	TMap<FString, FString> ExternalProviders;
	TMap<FString, FString> UnavailableDeferred;
};

struct FHotUpdateDependencyEdge
{
	FString SourceKey;
	FString TargetKey;
	EHotUpdateSourceRelation Relation;
	// 起点可达、策略允许且终点可遍历。含回边和共享父边，不仅是首次发现的树边。
	bool bTraversed = false;

	bool operator==(const FHotUpdateDependencyEdge& Other) const
	{
		return Relation == Other.Relation && bTraversed == Other.bTraversed
			&& SourceKey.Equals(Other.SourceKey, ESearchCase::CaseSensitive)
			&& TargetKey.Equals(Other.TargetKey, ESearchCase::CaseSensitive);
	}
};

struct FHotUpdateDependencyNode
{
	EHotUpdateDependencyKind Kind = EHotUpdateDependencyKind::Project;
	EHotUpdateDependencySource Source = EHotUpdateDependencySource::Unknown;
	bool bSelectionKnown = false;
	bool bDependenciesComplete = false;
	bool bReachable = false;
	TArray<FHotUpdateInputReason> SelectionReasons;
	TArray<FHotUpdateExcludedInput> Exclusions;
	FHotUpdateSourcePlacement Placement;
	FString StartupReason;
	FString ExternalSource;
	FString UnavailableDeferredReason;
	TArray<int32> ParentEdges; // GetEdges() 下标，含所有直接引用者
	TArray<int32> ChildEdges;
};

struct FHotUpdateDependencyStats
{
	int32 ScannedEntries = 0; // 快照的文件条目数，含 UFS，不含 TraversalOnly
	int64 SourceBytes = 0;     // 上述所有文件的源大小，不是本次补丁大小
	int32 UniqueQueries = 0;   // 策略展开时查询的唯一包数，含只遍历包，不含 UFS 和非文件
	double ElapsedSeconds = 0;
};

/** 只读值图。索引全部直接事实，另按策略计算可达集合；不访问注册表、磁盘或 UObject。 */
class HOTUPDATECORE_API FHotUpdateDependencyGraph
{
public:
	static FHotUpdateDependencyGraph Build(const FHotUpdateSourceSnapshot& Snapshot, EHotUpdateBuildDependency Policy,
		const FHotUpdateDependencyEvidence& Evidence = {});

	/** B 未产生快照时，仅追查同次 A 的原始包边。即使 A 已完成也始终 Incomplete，绝不返回入选文件。 */
	static FHotUpdateDependencyGraph TraceIncomplete(const FHotUpdateProjectInputs& Inputs, EHotUpdateBuildDependency Policy,
		const FHotUpdateDependencyEvidence& Evidence = {});

	EHotUpdateDependencyState GetState() const { return State; }
	bool IsComplete() const { return State == EHotUpdateDependencyState::Complete; }
	const FHotUpdateDependencyStats& GetStats() const { return Stats; }
	const TArray<FString>& GetRoots() const { return Roots; }
	/** 仅策略可达的快照文件，不等于待打包集合。 */
	const TArray<FString>& GetSelectedKeys() const { return SelectedKeys; }
	/** 按键排序，包含未被策略选中的节点、仅遍历包、排除项和非文件终端。 */
	const TMap<FString, FHotUpdateDependencyNode>& GetNodes() const { return Nodes; }
	const FHotUpdateDependencyNode* FindNode(const FString& Key) const { return Nodes.Find(Key); }
	const TArray<FHotUpdateDependencyEdge>& GetEdges() const { return Edges; }
	/** 需核查的硬边下标：缺项（含声称外部提供）、排除或延迟不可用。独立于选择策略。 */
	const TArray<int32>& GetHardFindings() const { return HardFindings; }

	/** 已知根到目标的一条最短路径。根自身返回 true 和空路径；Direct 包括策略未采用的边和终端。 */
	bool FindShortestPath(const FString& TargetKey, TArray<FHotUpdateDependencyEdge>& OutPath,
		EHotUpdateDependencyView View = EHotUpdateDependencyView::Policy) const;
	/** 锁定最后一条边，避免较短的软引用或另一父节点掩盖问题。起点策略不可达时回查直接事实。 */
	bool FindReferencePath(int32 EdgeIndex, TArray<FHotUpdateDependencyEdge>& OutPath) const;

private:
	void Index(const TArray<FHotUpdateExcludedInput>& Exclusions, EHotUpdateBuildDependency Policy,
		const FHotUpdateDependencyEvidence& Evidence);
	TMap<FString, int32> Walk(EHotUpdateDependencyView View, const FString* Target, int32* QueryCount = nullptr) const;

	EHotUpdateDependencyState State = EHotUpdateDependencyState::Incomplete;
	FHotUpdateDependencyStats Stats;
	TMap<FString, FHotUpdateDependencyNode> Nodes;
	TArray<FHotUpdateDependencyEdge> Edges;
	TArray<FString> Roots;
	TArray<FString> SelectedKeys;
	TArray<int32> HardFindings;
	TMap<FString, int32> FirstParents; // 每个可达节点最多一条前驱，不存传递路径。
};
