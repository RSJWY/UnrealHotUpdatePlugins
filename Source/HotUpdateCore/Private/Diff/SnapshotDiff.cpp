// Copyright czm. All Rights Reserved.

#include "Diff/SnapshotDiff.h"
#include "Assets/SourcePaths.h"
#include "Containers/Set.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"

namespace HotUpdateDiff
{
	using ESeverity = EHotUpdateDiagnosticSeverity;
	using EFact = EHotUpdateMissingFact;
	using EKind = EHotUpdateSourceKind;
	using ESource = EHotUpdateDependencySource;
	using FGraph = FHotUpdateDependencyGraph;
	using FEntry = FHotUpdateSourceEntry;
	using FDiff = FHotUpdateSnapshotDiff;
	using FChange = FHotUpdateSnapshotChange;

	struct FPair
	{
		const FEntry* Old = nullptr;
		const FEntry* New = nullptr;
	};

	static bool Less(const FString& A, const FString& B)
	{
		return A.Compare(B, ESearchCase::CaseSensitive) < 0;
	}

	static void Incomplete(FDiff& Diff, const FString& Key, const FString& Message)
	{
		Diff.Diagnostics.Add({ TEXT("IncompleteScan"), ESeverity::Error, TEXT("CompareSnapshots"), Key, Message,
			TEXT("请核实源文件、读取权限和收集范围后重新扫描。") });
	}

	// 02 的旧清单允许保留包头后缀。仅在预览索引中按包身份匹配，绝不裁掉 UFS 的扩展名。
	static bool CanonicalKey(const FEntry& Entry, FString& Key)
	{
		if (Entry.Kind == EKind::UFS)
		{
			return HotUpdateSnapshot::NormalizeDirectory(Key)
				&& Key.Find(TEXT("/"), ESearchCase::CaseSensitive, ESearchDir::FromStart, 1) != INDEX_NONE;
		}
		const FString Extension = FPaths::GetExtension(Key);
		if (!Extension.IsEmpty() && FPackageName::IsPackageExtension(*Extension))
		{
			Key.LeftChopInline(Extension.Len() + 1);
		}
		return Entry.Kind == EKind::Package && HotUpdateSnapshot::NormalizePackage(Key);
	}

	static bool Index(const FHotUpdateSourceSnapshot& Snapshot, bool bBase, bool bHistoryOnly,
		TMap<FString, FPair>& Pairs, FDiff& Diff)
	{
		bool bComplete = Snapshot.IsComplete();
		Diff.Diagnostics.Append(Snapshot.Diagnostics);
		for (const auto& Diagnostic : Snapshot.Diagnostics)
		{
			if (Diagnostic.Severity == ESeverity::Error)
			{
				bComplete = false;
				if (Diagnostic.Code != TEXT("IncompleteScan"))
				{
					Incomplete(Diff, Diagnostic.ResourceKey, Diagnostic.Message);
				}
			}
		}
		if (!Snapshot.IsComplete() || (Snapshot.Status == EHotUpdateInputStatus::Empty) != Snapshot.Entries.IsEmpty())
		{
			bComplete = false;
			Incomplete(Diff, {}, bBase ? TEXT("基准快照不完整或状态不符。") : TEXT("当前扫描未完成或状态不符。"));
		}
		int64 Total = 0;
		bool bHasPackage = false;
		for (const FEntry& Entry : Snapshot.Entries)
		{
			FString Key = Entry.Key;
			// 旧四类比较接收的已经是原清单/Builder 的键；不改变相对键、空哈希或旧大小的含义。
			if (!bHistoryOnly && (!CanonicalKey(Entry, Key) || Entry.SourceHash.TrimStartAndEnd().IsEmpty()
				|| Entry.SourceBytes < 0 || Entry.SourceBytes > MAX_int64 - Total))
			{
				Incomplete(Diff, Entry.Key, TEXT("源键、哈希或源大小无效。"));
				bComplete = false;
				continue;
			}
			if (!bHistoryOnly)
			{
				Total += Entry.SourceBytes;
				bHasPackage |= Entry.Kind == EKind::Package;
			}
			auto& Pair = Pairs.FindOrAdd(Key);
			const FEntry*& Slot = bBase ? Pair.Old : Pair.New;
			if (Slot || (!bHistoryOnly && Pair.Old && Pair.Old->Kind != Entry.Kind))
			{
				Diff.Diagnostics.Add({ TEXT("KeyConflict"), ESeverity::Error, TEXT("CompareSnapshots"), Key,
					TEXT("同一规范键重复或类型冲突。"), TEXT("请核对包名、挂载键及源记录。") });
				bComplete = false;
				continue;
			}
			Slot = &Entry;
		}
		if (bComplete && !bHistoryOnly && (Snapshot.Status == EHotUpdateInputStatus::Ready) != bHasPackage)
		{
			Incomplete(Diff, {}, TEXT("采集状态与 UE 包记录不一致。"));
			return false;
		}
		return bComplete;
	}

	static void Explain(const FGraph& Graph, const FString& Key, FChange& Change)
	{
		Change.bPathKnown = Graph.FindShortestPath(Key, Change.Path)
			|| Graph.FindShortestPath(Key, Change.Path, EHotUpdateDependencyView::Direct);
		const FString& Root = Change.Path.IsEmpty() ? Key : Change.Path[0].SourceKey;
		if (const auto* Node = Graph.FindNode(Root))
		{
			Change.SelectionReasons = Node->SelectionReasons;
		}
	}

	static void ClassifyMissing(FChange& Change, bool bComplete, bool bScopeChanged,
		const FHotUpdateMissingEvidence* Evidence, const FGraph& Current, FDiff& Diff)
	{
		EFact Fact = EFact::Unknown;
		if (!bComplete)
		{
			Change.Detail = TEXT("扫描不完整，不能核实缺失原因。");
		}
		else if (Evidence && Evidence->Fact == EFact::Unknown)
		{
			// 逐键追查发现锁定等读取问题，不能被其他范围变化掩盖。
			Change.Detail = Evidence->Detail;
		}
		else if (const auto* Node = Current.FindNode(Change.Key); Node && !Node->Exclusions.IsEmpty())
		{
			Fact = EFact::OutOfScope;
			const auto& Exclusion = Node->Exclusions[0];
			Change.Detail = Exclusion.Rule;
			if (Change.Detail.IsEmpty())
			{
				Change.Detail = Exclusion.Reason == EHotUpdateInputExclusion::External
					? TEXT("当前规则排除外部包。") : TEXT("当前规则排除非文件包。");
			}
		}
		else if (Node && Node->Source == ESource::TraversalOnly)
		{
			Fact = EFact::OutOfScope;
			Change.Detail = TEXT("当前范围只遍历该包，不再收集其源文件。");
		}
		else if (Evidence)
		{
			Fact = Evidence->Fact;
			Change.Detail = Evidence->Detail;
		}
		else if (bScopeChanged)
		{
			Fact = EFact::OutOfScope;
			Change.Detail = TEXT("收集范围摘要不同，旧键不在当前集合中。");
		}

		if (Fact == EFact::ConfirmedDeleted)
		{
			Change.Reason = TEXT("DeletionUnsupported");
			Diff.Diagnostics.Add({ Change.Reason, ESeverity::Error, TEXT("CompareSnapshots"), Change.Key,
				TEXT("已确认源文件删除，补丁无法移除旧容器中的文件。"), TEXT("请恢复源文件或发布新首包。") });
			Diff.Deleted.Add(MoveTemp(Change));
		}
		else if (Fact == EFact::OutOfScope)
		{
			Change.Reason = TEXT("ScopeChanged");
			Diff.Diagnostics.Add({ Change.Reason, ESeverity::Error, TEXT("CompareSnapshots"), Change.Key,
				TEXT("旧键超出收集范围：") + Change.Detail, TEXT("请恢复原收集规则或重建首包。") });
			Diff.OutOfScope.Add(MoveTemp(Change));
		}
		else
		{
			Change.Reason = TEXT("IncompleteScan");
			if (Change.Detail.IsEmpty())
			{
				Change.Detail = TEXT("缺少该键的范围和源文件核实结果，不能认定删除。");
			}
			Incomplete(Diff, Change.Key, Change.Detail);
			Diff.Unknown.Add(MoveTemp(Change));
		}
	}

	// 图已按 (Source, Target, Relation) 去重排序。bTraversed 是策略结果，不是边事实。
	static bool SameEdges(const FGraph& Base, const FHotUpdateDependencyNode& Old,
		const FGraph& Current, const FHotUpdateDependencyNode& New)
	{
		if (Old.ChildEdges.Num() != New.ChildEdges.Num())
		{
			return false;
		}
		for (int32 I = 0; I < Old.ChildEdges.Num(); ++I)
		{
			const auto& A = Base.GetEdges()[Old.ChildEdges[I]];
			const auto& B = Current.GetEdges()[New.ChildEdges[I]];
			if (A.Relation != B.Relation || !A.TargetKey.Equals(B.TargetKey, ESearchCase::CaseSensitive))
			{
				return false;
			}
		}
		return true;
	}

	// 外部图可能来自更早的扫描。仅比较原始事实，不把策略、启动根或外部提供方当成边的变化。
	static bool MatchesSnapshot(const FGraph& Graph, const FHotUpdateSourceSnapshot& Snapshot)
	{
		if (Graph.GetStats().ScannedEntries != Snapshot.Entries.Num())
		{
			return false;
		}
		int32 TraversalCount = 0;
		int32 ExclusionCount = 0;
		for (const auto& Pair : Graph.GetNodes())
		{
			TraversalCount += Pair.Value.Source == ESource::TraversalOnly;
			ExclusionCount += Pair.Value.Exclusions.Num();
		}
		if (TraversalCount != Snapshot.TraversalOnly.Num() || ExclusionCount != Snapshot.Exclusions.Num())
		{
			return false;
		}
		for (const auto& Item : Snapshot.Exclusions)
		{
			const auto* Node = Graph.FindNode(Item.PackageName);
			if (!Node || !Node->Exclusions.ContainsByPredicate([&](const auto& E)
				{ return E.Reason == Item.Reason && E.Rule == Item.Rule; }))
			{
				return false;
			}
		}
		TSet<TPair<FString, EHotUpdateSourceRelation>> Edges;
		const auto MatchesEdges = [&](const FHotUpdateSourceNode& Source, const FHotUpdateDependencyNode& Node)
		{
			if (!Source.bDependenciesComplete || !Node.bDependenciesComplete)
			{
				return Source.bDependenciesComplete == Node.bDependenciesComplete;
			}
			Edges.Reset();
			for (const auto& Edge : Source.DirectDependencies)
			{
				Edges.Add({ Edge.TargetKey, Edge.Relation });
			}
			for (int32 Index : Node.ChildEdges)
			{
				const auto& Edge = Graph.GetEdges()[Index];
				if (!Edges.Remove({ Edge.TargetKey, Edge.Relation }))
				{
					return false;
				}
			}
			return Edges.IsEmpty();
		};
		for (const auto& Entry : Snapshot.Entries)
		{
			const auto* Node = Graph.FindNode(Entry.Key);
			if (!Node || Node->Source != ESource::Entry || (Entry.Kind == EKind::UFS) != (Node->Kind == EHotUpdateDependencyKind::UFS)
				|| Entry.bSelectionKnown != Node->bSelectionKnown || !MatchesEdges(Entry, *Node)
				|| (Entry.bSelectionKnown && (Entry.SelectionReasons.Num() != Node->SelectionReasons.Num()
					|| Entry.SelectionReasons.ContainsByPredicate([&](const auto& R) { return !Node->SelectionReasons.Contains(R); }))))
			{
				return false;
			}
		}
		for (const auto& Source : Snapshot.TraversalOnly)
		{
			const auto* Node = Graph.FindNode(Source.Key);
			if (!Node || Node->Source != ESource::TraversalOnly || !MatchesEdges(Source, *Node))
			{
				return false;
			}
		}
		return true;
	}

	static void CompareDependencies(const FGraph& Base, const FGraph& Current, const TMap<FString, FPair>& Pairs,
		bool bCookChanged, FDiff& Diff)
	{
		// 不沿反向边递归扩张。依赖源内容变化与“边本身变化”是两种不同的复核依据。
		TSet<FString> Modified;
		for (const auto& Item : Diff.Modified)
		{
			Modified.Add(Item.Key);
		}
		TSet<FString> Review;
		const auto CompareNode = [&](const FString& Key, const FHotUpdateDependencyNode* Old,
			const FHotUpdateDependencyNode* New)
		{
			if (!Old || !New || !Old->bDependenciesComplete || !New->bDependenciesComplete)
			{
				Diff.DependencyUnknown.Add(Key);
			}
			else if (!SameEdges(Base, *Old, Current, *New))
			{
				Diff.DependencyChanged.Add(Key);
				Review.Add(Key);
				Diff.Diagnostics.Add({ TEXT("DependencyChanged"), ESeverity::Info, TEXT("CompareSnapshots"), Key,
					TEXT("直接依赖目标或硬软关系变化。"), TEXT("请核对依赖路径和提供方。") });
			}
			// 历史边未知时仍能核实当前直接依赖的源已变化，不据此声称历史边发生了改变。
			if (New && New->bDependenciesComplete && New->ChildEdges.ContainsByPredicate([&](int32 Edge)
			{
				return Modified.Contains(Current.GetEdges()[Edge].TargetKey);
			}))
			{
				Review.Add(Key);
			}
		};
		for (const auto& Pair : Pairs)
		{
			const auto& Sources = Pair.Value;
			if (Sources.Old && Sources.New && Sources.New->Kind == EKind::Package)
			{
				// 按规范身份匹配，但各自图中的键仍保留原始包头写法。
				CompareNode(Pair.Key, Base.FindNode(Sources.Old->Key), Current.FindNode(Sources.New->Key));
			}
		}
		for (const auto& Pair : Current.GetNodes())
		{
			if (Pair.Value.Source == ESource::TraversalOnly)
			{
				const auto* Old = Base.FindNode(Pair.Key);
				if (Old && Old->Source == ESource::TraversalOnly)
				{
					CompareNode(Pair.Key, Old, &Pair.Value);
				}
			}
		}
		Diff.DependencyUnknown.Sort(&Less);
		Diff.DependencyChanged.Sort(&Less);
		for (const auto& Change : Diff.Unchanged)
		{
			if (Change.Kind == EKind::Package && (bCookChanged || Review.Contains(Change.Key)))
			{
				Diff.CookReview.Add(Change.Key);
				Diff.Diagnostics.Add({ TEXT("CookReview"), ESeverity::Warning, TEXT("CompareSnapshots"), Change.Key,
					TEXT("源哈希未变，但依赖或 Cook 条件变化。"), TEXT("请复核是否需要扩大 Cook 范围。") });
			}
		}
	}

	static void SuggestRenames(FDiff& Diff)
	{
		if (Diff.Deleted.IsEmpty() || Diff.Added.IsEmpty())
		{
			return;
		}
		TMap<FString, FString> Examples;
		for (const auto& Item : Diff.Added)
		{
			Examples.FindOrAdd(Item.NewHash, Item.Key);
		}
		for (const auto& Item : Diff.Deleted)
		{
			if (const auto* Key = Examples.Find(Item.OldHash))
			{
				Diff.Diagnostics.Add({ TEXT("PossibleRename"), ESeverity::Info, TEXT("CompareSnapshots"), Item.Key,
					FString::Printf(TEXT("新增同哈希键 %s，可能是重命名。"), **Key), TEXT("请核实引用，仍按删除和新增分别处理。") });
			}
		}
	}

	FHotUpdateSnapshotDiff CompareSnapshots(const FHotUpdateSourceSnapshot& Base,
		const FHotUpdateSourceSnapshot& Current, const FHotUpdateDiffOptions& Options)
	{
		FDiff Diff;
		TMap<FString, FPair> Pairs;
		Pairs.Reserve(FMath::Max(Base.Entries.Num(), Current.Entries.Num()));
		const bool bBaseComplete = Index(Base, true, Options.bHistoryOnly, Pairs, Diff);
		const bool bCurrentComplete = Index(Current, false, Options.bHistoryOnly, Pairs, Diff);
		bool bComplete = bBaseComplete && bCurrentComplete;
		if (!bComplete && Options.bHistoryOnly)
		{
			return Diff; // 解析失败或截断时也不能向历史展示投影出整批删除。
		}
		Pairs.KeySort(&Less);
		const bool bScopeChanged = !Base.ScopeDigest.IsEmpty() && !Current.ScopeDigest.IsEmpty()
			&& Base.ScopeDigest != Current.ScopeDigest;
		FGraph OldGraph, NewGraph;
		if (!Options.bHistoryOnly)
		{
			if (!Options.BaseGraph)
			{
				OldGraph = FGraph::Build(Base, EHotUpdateBuildDependency::IncludeAll);
			}
			if (!Options.CurrentGraph)
			{
				NewGraph = FGraph::Build(Current, EHotUpdateBuildDependency::IncludeAll);
			}
		}
		const FGraph& Before = Options.BaseGraph ? *Options.BaseGraph : OldGraph;
		const FGraph& After = Options.CurrentGraph ? *Options.CurrentGraph : NewGraph;
		if (bComplete && !Options.bHistoryOnly && (Before.GetState() == EHotUpdateDependencyState::Incomplete
			|| After.GetState() == EHotUpdateDependencyState::Incomplete
			|| (Options.BaseGraph && !MatchesSnapshot(Before, Base))
			|| (Options.CurrentGraph && !MatchesSnapshot(After, Current))))
		{
			Incomplete(Diff, {}, TEXT("依赖图不完整或与本次源快照不符。"));
			bComplete = false;
		}

		for (const auto& Pair : Pairs)
		{
			const auto* Old = Pair.Value.Old;
			const auto* New = Pair.Value.New;
			FChange Change;
			Change.Key = Pair.Key;
			Change.Kind = New ? New->Kind : Old->Kind;
			if (Old)
			{
				Change.OldHash = Old->SourceHash;
				Change.OldSize = Old->SourceBytes;
			}
			if (New)
			{
				Change.NewHash = New->SourceHash;
				Change.NewSize = New->SourceBytes;
			}
			if (!New)
			{
				if (Options.bHistoryOnly)
				{
					Change.Reason = TEXT("AbsentFromManifest");
					Diff.Deleted.Add(MoveTemp(Change));
				}
				else
				{
					Explain(Before, Old->Key, Change);
					ClassifyMissing(Change, bComplete, bScopeChanged, Options.Missing.Find(Pair.Key), After, Diff);
				}
			}
			else if (Old && Old->SourceHash == New->SourceHash)
			{
				Change.Reason = TEXT("Unchanged");
				Diff.Unchanged.Add(MoveTemp(Change));
			}
			else
			{
				if (!Options.bHistoryOnly)
				{
					Explain(After, New->Key, Change);
				}
				Change.Reason = Old ? TEXT("HashChanged") : TEXT("Added");
				Diff.SourceBytesToPack += Change.NewSize;
				Diff.SourceBytesDelta += Change.NewSize - Change.OldSize;
				Diff.EstimatedCookPackages += Change.Kind == EKind::Package;
				(Old ? Diff.Modified : Diff.Added).Add(MoveTemp(Change));
			}
		}
		for (const auto& Deleted : Diff.Deleted)
		{
			Diff.SourceBytesDelta -= Deleted.OldSize;
		}
		if (Options.bHistoryOnly)
		{
			Diff.Status = EHotUpdateDiffStatus::Compared;
			return Diff;
		}

		if (bComplete)
		{
			CompareDependencies(Before, After, Pairs, Options.bCookConditionsChanged || Base.Platform != Current.Platform
				|| Base.TextureFormat != Current.TextureFormat, Diff);
			SuggestRenames(Diff);
		}
		if (!Diff.Diagnostics.ContainsByPredicate([](const auto& D) { return D.Severity == ESeverity::Error; }))
		{
			Diff.Status = Diff.Added.IsEmpty() && Diff.Modified.IsEmpty() ? EHotUpdateDiffStatus::NoChanges : EHotUpdateDiffStatus::Ready;
			if (Diff.Status == EHotUpdateDiffStatus::NoChanges)
			{
				Diff.Diagnostics.Add({ TEXT("NoChanges"), ESeverity::Info, TEXT("CompareSnapshots"), {},
					TEXT("未发现源文件增删或哈希变化。"), {} });
			}
		}
		Diff.Diagnostics.Sort([](const auto& A, const auto& B)
		{
			if (A.Severity != B.Severity) return A.Severity > B.Severity;
			const int32 Order = A.ResourceKey.Compare(B.ResourceKey, ESearchCase::CaseSensitive);
			if (Order != 0) return Order < 0;
			if (A.Code != B.Code) return A.Code.LexicalLess(B.Code);
			if (A.Step != B.Step) return A.Step.LexicalLess(B.Step);
			const int32 MessageOrder = A.Message.Compare(B.Message, ESearchCase::CaseSensitive);
			return MessageOrder != 0 ? MessageOrder < 0 : Less(A.Remedy, B.Remedy);
		});
		return Diff;
	}
}
