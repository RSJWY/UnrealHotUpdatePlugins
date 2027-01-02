// Copyright czm. All Rights Reserved.

#include "Dependencies/DependencyGraph.h"
#include "Algo/Reverse.h"
#include "Algo/Unique.h"
#include "HAL/PlatformTime.h"
#include "Misc/PackageName.h"

namespace HotUpdateDependencies
{
	using ESource = EHotUpdateDependencySource;
	using EKind = EHotUpdateDependencyKind;
	using EState = EHotUpdateDependencyState;
	using EPolicy = EHotUpdateBuildDependency;
	using ERelation = EHotUpdateSourceRelation;

	static bool Less(const FString& A, const FString& B)
	{
		return A.Compare(B, ESearchCase::CaseSensitive) < 0;
	}

	static bool EdgeLess(const FHotUpdateDependencyEdge& A, const FHotUpdateDependencyEdge& B)
	{
		const int32 Order = A.SourceKey.Compare(B.SourceKey, ESearchCase::CaseSensitive);
		if (Order != 0)
		{
			return Order < 0;
		}
		const int32 TargetOrder = A.TargetKey.Compare(B.TargetKey, ESearchCase::CaseSensitive);
		return TargetOrder != 0 ? TargetOrder < 0 : A.Relation < B.Relation;
	}

	static bool Allows(EPolicy Policy, ERelation Relation)
	{
		return Policy == EPolicy::IncludeAll || (Policy == EPolicy::HardOnly && Relation == ERelation::Hard)
			|| (Policy == EPolicy::SoftOnly && Relation == ERelation::Soft);
	}

	static void Classify(const FString& Key, FHotUpdateDependencyNode& Node, EState State)
	{
		Node.Exclusions.Sort([](const auto& A, const auto& B)
		{
			return A.Reason != B.Reason ? A.Reason < B.Reason : Less(A.Rule, B.Rule);
		});
		if (FPackageName::IsScriptPackage(Key) || FPackageName::IsMemoryPackage(Key)
			|| Node.Exclusions.ContainsByPredicate([](const auto& Item) { return Item.Reason == EHotUpdateInputExclusion::NonFile; }))
		{
			Node.Source = ESource::NonFile;
			Node.Kind = EKind::NonFile;
			return;
		}
		if (Node.Kind != EKind::UFS)
		{
			Node.Kind = Key.StartsWith(TEXT("/Game/")) ? EKind::Project
				: Key.StartsWith(TEXT("/Engine/")) ? EKind::Engine : EKind::Plugin;
		}
		// NeverCook/EditorContent 可能只排除了直接根，外部包也可能仅被遍历。实际记录优先。
		if (Node.Source == ESource::Unknown)
		{
			if (!Node.Exclusions.IsEmpty())
			{
				Node.Source = ESource::Excluded;
			}
			else if (State != EState::Incomplete)
			{
				Node.Source = ESource::Missing;
			}
		}
	}
}

FHotUpdateDependencyGraph FHotUpdateDependencyGraph::Build(const FHotUpdateSourceSnapshot& Snapshot,
	EHotUpdateBuildDependency Policy, const FHotUpdateDependencyEvidence& Evidence)
{
	using namespace HotUpdateDependencies;
	const double Start = FPlatformTime::Seconds();
	if (!Snapshot.IsComplete() || Policy > EPolicy::None || Snapshot.Diagnostics.ContainsByPredicate(
		[](const auto& Item) { return Item.Severity == EHotUpdateDiagnosticSeverity::Error; }))
	{
		return {};
	}
	FHotUpdateDependencyGraph Graph;
	Graph.State = EState::Complete;
	Graph.Stats.ScannedEntries = Snapshot.Entries.Num();
	Graph.Nodes.Reserve(Snapshot.Entries.Num() + Snapshot.TraversalOnly.Num());
	const auto Import = [&](const FHotUpdateSourceNode& Input, ESource Source)
	{
		if (Input.Key.IsEmpty() || Graph.Nodes.Contains(Input.Key))
		{
			return false;
		}
		auto& Node = Graph.Nodes.Add(Input.Key);
		Node.Source = Source;
		Node.bDependenciesComplete = Input.bDependenciesComplete;
		if (!Input.bDependenciesComplete)
		{
			Graph.State = EState::Unknown;
			return true; // 不信任历史快照中的残留边。仅 TraceIncomplete 可追查同次失败采集的原始边。
		}
		for (const auto& Dependency : Input.DirectDependencies)
		{
			if (Dependency.TargetKey.IsEmpty() || Dependency.Relation > ERelation::Soft)
			{
				return false;
			}
			Graph.Edges.Add({ Input.Key, Dependency.TargetKey, Dependency.Relation });
		}
		return true;
	};
	for (const auto& Entry : Snapshot.Entries)
	{
		if (Entry.SourceBytes < 0 || Entry.SourceBytes > MAX_int64 - Graph.Stats.SourceBytes
			|| Entry.SourceHash.IsEmpty() || Entry.Kind > EHotUpdateSourceKind::UFS
			|| (Entry.Kind == EHotUpdateSourceKind::UFS && !Entry.DirectDependencies.IsEmpty())
			|| !Import(Entry, ESource::Entry))
		{
			return {};
		}
		Graph.Stats.SourceBytes += Entry.SourceBytes;
		auto& Node = Graph.Nodes.FindChecked(Entry.Key);
		Node.Kind = Entry.Kind == EHotUpdateSourceKind::UFS ? EKind::UFS : EKind::Project;
		Node.Placement = Entry.Placement;
		Node.bSelectionKnown = Entry.bSelectionKnown;
		if (Entry.bSelectionKnown)
		{
			Node.SelectionReasons = Entry.SelectionReasons;
		}
		else
		{
			Graph.State = EState::Unknown;
		}
	}
	for (const auto& Input : Snapshot.TraversalOnly)
	{
		if (!Import(Input, ESource::TraversalOnly))
		{
			return {};
		}
	}
	Graph.Index(Snapshot.Exclusions, Policy, Evidence);
	Graph.Stats.ElapsedSeconds = FPlatformTime::Seconds() - Start;
	return Graph;
}

FHotUpdateDependencyGraph FHotUpdateDependencyGraph::TraceIncomplete(const FHotUpdateProjectInputs& Inputs,
	EHotUpdateBuildDependency Policy, const FHotUpdateDependencyEvidence& Evidence)
{
	using namespace HotUpdateDependencies;
	const double Start = FPlatformTime::Seconds();
	FHotUpdateDependencyGraph Graph;
	// 只取包名、原因和已知边。不从本机路径拼键，不构造伪快照，也不补查缺失的目标。
	const auto Import = [&](const FHotUpdateInputPackage& Package, ESource Source)
	{
		auto& Node = Graph.Nodes.FindOrAdd(Package.PackageName);
		Node.Source = Source;
		Node.bSelectionKnown = Source == ESource::DiagnosticOnly;
		Node.SelectionReasons.Append(Package.RootReasons);
		Node.bDependenciesComplete = Package.bDependenciesComplete;
		for (const auto& Target : Package.HardDependencies)
		{
			Graph.Edges.Add({ Package.PackageName, Target, ERelation::Hard });
		}
		for (const auto& Target : Package.SoftDependencies)
		{
			Graph.Edges.Add({ Package.PackageName, Target, ERelation::Soft });
		}
	};
	for (const auto& Package : Inputs.Packages)
	{
		Import(Package, ESource::DiagnosticOnly);
	}
	for (const auto& Package : Inputs.TraversalOnly)
	{
		Import(Package, ESource::TraversalOnly);
	}
	// 读错、脏包、取消后未查到目标都不能据此判缺包。A 会把查询失败的包也留在 Packages 中。
	for (const auto& Diagnostic : Inputs.Diagnostics)
	{
		if (Diagnostic.Code == TEXT("MissingPackage") && !Diagnostic.ResourceKey.IsEmpty())
		{
			Graph.Nodes.FindOrAdd(Diagnostic.ResourceKey).Source = ESource::Missing;
		}
	}
	Graph.Index(Inputs.Exclusions, Policy, Evidence);
	Graph.Stats.ElapsedSeconds = FPlatformTime::Seconds() - Start;
	return Graph;
}

void FHotUpdateDependencyGraph::Index(const TArray<FHotUpdateExcludedInput>& Exclusions,
	EHotUpdateBuildDependency Policy, const FHotUpdateDependencyEvidence& Evidence)
{
	using namespace HotUpdateDependencies;
	for (const auto& Item : Exclusions)
	{
		Nodes.FindOrAdd(Item.PackageName).Exclusions.Add(Item);
	}

	// 先建完整的双向索引，再谈策略和 visited。排序同时固定了同层选择与父边的显示顺序。
	Edges.Sort(EdgeLess);
	Edges.SetNum(Algo::Unique(Edges));
	for (int32 I = 0; I < Edges.Num(); ++I)
	{
		const auto& Edge = Edges[I];
		Nodes.FindChecked(Edge.SourceKey).ChildEdges.Add(I);
		Nodes.FindOrAdd(Edge.TargetKey).ParentEdges.Add(I);
	}

	Nodes.KeySort(&Less);
	for (auto& Pair : Nodes)
	{
		const FString& Key = Pair.Key;
		auto& Node = Pair.Value;
		Classify(Key, Node, State);
		if (Node.Source == ESource::Entry && !Node.bSelectionKnown && !Node.bDependenciesComplete)
		{
			continue; // 只有旧文件清单，不能拿本次启动规则和外部证据补全历史。
		}
		Node.ExternalSource = Evidence.ExternalProviders.FindRef(Key).TrimStartAndEnd();
		Node.UnavailableDeferredReason = Evidence.UnavailableDeferred.FindRef(Key).TrimStartAndEnd();
		if (Node.bSelectionKnown && Node.Source != ESource::NonFile)
		{
			Node.StartupReason = Evidence.StartupRoots.FindRef(Key).TrimStartAndEnd();
			Node.SelectionReasons.Sort([](const auto& A, const auto& B)
			{
				return A.Origin != B.Origin ? A.Origin < B.Origin : Less(A.Rule, B.Rule);
			});
			Node.SelectionReasons.SetNum(Algo::Unique(Node.SelectionReasons));
			if (!Node.SelectionReasons.IsEmpty() || !Node.StartupReason.IsEmpty())
			{
				Roots.Add(Key);
			}
		}
	}

	for (int32 I = 0; I < Edges.Num(); ++I)
	{
		auto& Edge = Edges[I];
		const auto& Target = Nodes.FindChecked(Edge.TargetKey);
		if (Edge.Relation == ERelation::Hard && (Target.Source == ESource::Missing || Target.Source == ESource::Excluded
			|| !Target.UnavailableDeferredReason.IsEmpty()))
		{
			HardFindings.Add(I);
		}
		// 此处只决定能否沿边走；BFS 结束后再去掉起点不可达的边。
		Edge.bTraversed = Allows(Policy, Edge.Relation) && Target.Kind != EKind::UFS
			&& (Target.Source == ESource::Entry || Target.Source == ESource::TraversalOnly || Target.Source == ESource::DiagnosticOnly);
	}
	FirstParents = Walk(EHotUpdateDependencyView::Policy, nullptr, &Stats.UniqueQueries);
	for (auto& Pair : Nodes)
	{
		auto& Node = Pair.Value;
		Node.bReachable = FirstParents.Contains(Pair.Key);
		if (Node.bReachable && Node.Source == ESource::Entry)
		{
			SelectedKeys.Add(Pair.Key);
		}
	}
	for (auto& Edge : Edges)
	{
		Edge.bTraversed = Edge.bTraversed && Nodes.FindChecked(Edge.SourceKey).bReachable;
	}
}

TMap<FString, int32> FHotUpdateDependencyGraph::Walk(EHotUpdateDependencyView View, const FString* Target, int32* QueryCount) const
{
	// 队列引用建好后不再移动的根和边。入队即登记，因此环、第二个父边、同对不同类型都不会重复查询。
	TMap<FString, int32> Parents;
	TArray<const FString*> Queue;
	for (const FString& Root : Roots)
	{
		Parents.Add(Root, INDEX_NONE);
		Queue.Add(&Root);
	}
	for (int32 Cursor = 0; Cursor < Queue.Num(); ++Cursor)
	{
		const FString& Key = *Queue[Cursor];
		if (Target && Key == *Target)
		{
			break;
		}
		const auto& Node = Nodes.FindChecked(Key);
		if (Node.Kind == EHotUpdateDependencyKind::UFS || Node.Source == EHotUpdateDependencySource::Missing
			|| (State == EHotUpdateDependencyState::Unknown && !Node.bDependenciesComplete))
		{
			continue;
		}
		if (QueryCount)
		{
			++*QueryCount;
		}
		for (int32 I : Node.ChildEdges)
		{
			const auto& Edge = Edges[I];
			if ((View == EHotUpdateDependencyView::Direct || Edge.bTraversed) && !Parents.Contains(Edge.TargetKey))
			{
				Parents.Add(Edge.TargetKey, I);
				Queue.Add(&Edge.TargetKey);
			}
		}
	}
	return Parents;
}

bool FHotUpdateDependencyGraph::FindShortestPath(const FString& TargetKey, TArray<FHotUpdateDependencyEdge>& OutPath,
	EHotUpdateDependencyView View) const
{
	OutPath.Reset();
	TMap<FString, int32> DirectParents;
	if (View == EHotUpdateDependencyView::Direct)
	{
		DirectParents = Walk(View, &TargetKey);
	}
	const auto& Parents = View == EHotUpdateDependencyView::Direct ? DirectParents : FirstParents;
	const int32* First = Parents.Find(TargetKey);
	if (!First)
	{
		return false;
	}
	for (int32 I = *First; I != INDEX_NONE; I = Parents.FindChecked(Edges[I].SourceKey))
	{
		OutPath.Add(Edges[I]);
	}
	Algo::Reverse(OutPath);
	return true;
}

bool FHotUpdateDependencyGraph::FindReferencePath(int32 EdgeIndex, TArray<FHotUpdateDependencyEdge>& OutPath) const
{
	OutPath.Reset();
	if (!Edges.IsValidIndex(EdgeIndex))
	{
		return false;
	}
	const auto& Edge = Edges[EdgeIndex];
	const auto View = FirstParents.Contains(Edge.SourceKey) ? EHotUpdateDependencyView::Policy : EHotUpdateDependencyView::Direct;
	if (!FindShortestPath(Edge.SourceKey, OutPath, View))
	{
		return false;
	}
	OutPath.Add(Edge);
	return true;
}
