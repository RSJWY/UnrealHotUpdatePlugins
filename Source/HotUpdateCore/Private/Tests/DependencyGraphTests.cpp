// Copyright czm. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS

#include "Dependencies/DependencyGraph.h"
#include "Algo/Reverse.h"
#include "Misc/AutomationTest.h"

namespace HotUpdateDependencyTests
{
	using FGraph = FHotUpdateDependencyGraph;
	using FPath = TArray<FHotUpdateDependencyEdge>;
	using EPolicy = EHotUpdateBuildDependency;
	using EOrigin = EHotUpdateInputOrigin;
	using ERelation = EHotUpdateSourceRelation;
	using ESource = EHotUpdateDependencySource;
	using EKind = EHotUpdateDependencyKind;
	using EView = EHotUpdateDependencyView;

	static FHotUpdateSourceEntry& Add(FHotUpdateSourceSnapshot& Snapshot, const FString& Key,
		TArray<FHotUpdateSourceDependency> Dependencies = {}, TArray<FHotUpdateInputReason> Reasons = {})
	{
		Snapshot.Status = EHotUpdateInputStatus::Ready;
		auto& Entry = Snapshot.Entries.AddDefaulted_GetRef();
		Entry.Key = Key;
		Entry.SourceHash = TEXT("hash");
		Entry.SourceBytes = 11;
		Entry.bSelectionKnown = true;
		Entry.SelectionReasons = MoveTemp(Reasons);
		Entry.bDependenciesComplete = true;
		Entry.DirectDependencies = MoveTemp(Dependencies);
		return Entry;
	}

	static FHotUpdateSourceSnapshot Sample()
	{
		FHotUpdateSourceSnapshot Snapshot;
		Add(Snapshot, TEXT("/Game/Map"), {
			{ TEXT("/Game/Icon"), ERelation::Soft }, { TEXT("/Game/Hero"), ERelation::Soft },
			{ TEXT("/Game/A") }, { TEXT("/Game/Hero") }, { TEXT("/Game/A") } },
			{ { EOrigin::AlwaysCook, TEXT("/Game") }, { EOrigin::MapsToCook, TEXT("/Game/Map") } });
		Add(Snapshot, TEXT("/Game/Other"), { { TEXT("/Game/Body") } }, { { EOrigin::Explicit, {} } });
		Add(Snapshot, TEXT("/Game/A"), { { TEXT("/Game/B") }, { TEXT("/Game/Body") } });
		Add(Snapshot, TEXT("/Game/B"), { { TEXT("/Game/A") } });
		Add(Snapshot, TEXT("/Game/Hero"), { { TEXT("/Game/Body") }, { TEXT("/Game/Body"), ERelation::Soft } });
		Add(Snapshot, TEXT("/Game/Body"));
		Add(Snapshot, TEXT("/Game/Icon"), { { TEXT("/Game/Badge"), ERelation::Soft } });
		Add(Snapshot, TEXT("/Game/Badge"));
		return Snapshot;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateDependencyCycleTest, "HotUpdate.Core.Snapshot.DependencyCycle",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateDependencyCycleTest::RunTest(const FString& Parameters)
{
	using namespace HotUpdateDependencyTests;
	const auto Snapshot = Sample();
	const auto Before = Snapshot.MakeStableSequence();
	const TArray<FString> Roots = { TEXT("/Game/Map"), TEXT("/Game/Other") };
	const auto Check = [&](EPolicy Policy, const TArray<FString>& Expected, int32 Traversed, int32 BodyParents)
	{
		const auto Graph = FGraph::Build(Snapshot, Policy);
		const auto* Map = Graph.FindNode(TEXT("/Game/Map"));
		const auto* Body = Graph.FindNode(TEXT("/Game/Body"));
		const auto* A = Graph.FindNode(TEXT("/Game/A"));
		TestTrue(TEXT("Exact policy set, root reasons and one expansion per reachable package"),
			Graph.IsComplete() && Graph.GetSelectedKeys() == Expected && Graph.GetRoots() == Roots
			&& Graph.GetStats().UniqueQueries == Expected.Num() && Map && Map->SelectionReasons.Num() == 2
			&& Map->SelectionReasons[0].Origin == EOrigin::MapsToCook && Map->SelectionReasons[1].Rule == TEXT("/Game"));
		int32 Followed = 0;
		int32 IntoBody = 0;
		for (const auto& Edge : Graph.GetEdges())
		{
			Followed += Edge.bTraversed;
			IntoBody += Edge.bTraversed && Edge.TargetKey == TEXT("/Game/Body");
		}
		TestTrue(TEXT("Deduplicate exact triples, retain back edges and both types independently of policy"),
			Graph.GetEdges().Num() == 11 && Followed == Traversed && IntoBody == BodyParents
			&& Body && Body->ParentEdges.Num() == 4 && A && A->ParentEdges.Num() == 2);
		FPath Path;
		const bool bFound = Graph.FindShortestPath(TEXT("/Game/Body"), Path);
		if (Policy == EPolicy::None)
		{
			TestTrue(TEXT("None has roots only; direct facts still traceable"), !bFound && Path.IsEmpty()
				&& Graph.FindShortestPath(TEXT("/Game/Body"), Path, EView::Direct) && Path.Num() == 1);
		}
		else if (Policy == EPolicy::SoftOnly)
		{
			TestTrue(TEXT("SoftOnly cannot shortcut through Other's hard edge"), bFound && Path.Num() == 2
				&& Path[0].SourceKey == TEXT("/Game/Map") && Path[0].TargetKey == TEXT("/Game/Hero")
				&& Path[0].Relation == ERelation::Soft && Path[1].Relation == ERelation::Soft);
		}
		else
		{
			TestTrue(TEXT("Shortest of several roots wins"), bFound && Path.Num() == 1
				&& Path[0].SourceKey == TEXT("/Game/Other") && Path[0].Relation == ERelation::Hard);
		}
		TestTrue(TEXT("Root has zero hops, not a failed lookup"), Graph.FindShortestPath(TEXT("/Game/Map"), Path)
			&& Path.IsEmpty() && !Graph.FindShortestPath(TEXT("/Game/Unknown"), Path));
	};
	Check(EPolicy::IncludeAll, { TEXT("/Game/A"), TEXT("/Game/B"), TEXT("/Game/Badge"), TEXT("/Game/Body"),
		TEXT("/Game/Hero"), TEXT("/Game/Icon"), TEXT("/Game/Map"), TEXT("/Game/Other") }, 11, 4);
	Check(EPolicy::HardOnly, { TEXT("/Game/A"), TEXT("/Game/B"), TEXT("/Game/Body"),
		TEXT("/Game/Hero"), TEXT("/Game/Map"), TEXT("/Game/Other") }, 7, 3);
	Check(EPolicy::SoftOnly, { TEXT("/Game/Badge"), TEXT("/Game/Body"), TEXT("/Game/Hero"),
		TEXT("/Game/Icon"), TEXT("/Game/Map"), TEXT("/Game/Other") }, 4, 1);
	Check(EPolicy::None, Roots, 0, 0);
	TestTrue(TEXT("No mutation or transitive paths in B"), !Before.IsEmpty() && Snapshot.MakeStableSequence() == Before);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateDependencyStabilityTest, "HotUpdate.Core.Snapshot.DependencyStability",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateDependencyStabilityTest::RunTest(const FString& Parameters)
{
	using namespace HotUpdateDependencyTests;
	auto Snapshot = Sample();
	// Equal hop count from the same root: A sorts before Hero, Hard before Soft.
	Snapshot.Entries[1].DirectDependencies.Reset();
	Snapshot.Entries[2].DirectDependencies.Add({ TEXT("/Game/Body"), ERelation::Soft });
	const auto Original = FGraph::Build(Snapshot, EPolicy::IncludeAll);
	for (int32 Pass = 0; Pass < 3; ++Pass)
	{
		Algo::Reverse(Snapshot.Entries);
		for (auto& Entry : Snapshot.Entries)
		{
			Algo::Reverse(Entry.DirectDependencies);
			Algo::Reverse(Entry.SelectionReasons);
			Entry.LocalSourcePath = TEXT("X:/NotPartOfGraph");
		}
		const auto Graph = FGraph::Build(Snapshot, EPolicy::IncludeAll);
		FPath Path;
		TArray<FString> Keys;
		Graph.GetNodes().GenerateKeyArray(Keys);
		TestTrue(TEXT("Stable sorted edges and shortest path, not DFS or input order"),
			Graph.GetEdges() == Original.GetEdges() && Graph.GetSelectedKeys() == Original.GetSelectedKeys()
			&& Keys == Graph.GetSelectedKeys() && Graph.FindShortestPath(TEXT("/Game/Body"), Path) && Path.Num() == 2
			&& Path[0].TargetKey == TEXT("/Game/A") && Path[1].Relation == ERelation::Hard);
		const auto* Body = Graph.FindNode(TEXT("/Game/Body"));
		if (!TestTrue(TEXT("Both typed edges from each parent"), Body && Body->ParentEdges.Num() == 4))
		{
			return false;
		}
		for (int32 Index : Body->ParentEdges)
		{
			TestTrue(TEXT("Can inspect each alternative, including Map -> Hero -> Body"),
				Graph.FindReferencePath(Index, Path) && Path.Num() == 2 && Path.Last() == Graph.GetEdges()[Index]
				&& Path[0].SourceKey == TEXT("/Game/Map") && Path[0].TargetKey == Path[1].SourceKey);
		}
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateDependencyEvidenceTest, "HotUpdate.Core.Snapshot.DependencyEvidence",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateDependencyEvidenceTest::RunTest(const FString& Parameters)
{
	using namespace HotUpdateDependencyTests;
	using EExclude = EHotUpdateInputExclusion;
	FHotUpdateSourceSnapshot Snapshot;
	Add(Snapshot, TEXT("/Game/Boot"), {
		{ TEXT("/Game/Bridge") }, { TEXT("/Game/Reintroduced") }, { TEXT("/Game/Late") },
		{ TEXT("/Game/Excluded") }, { TEXT("/Game/Absent") }, { TEXT("/Game/Absent"), ERelation::Soft },
		{ TEXT("/Engine/Provided") }, { TEXT("/Engine/Unproven") }, { TEXT("/Memory/Transient") },
		{ TEXT("/Script/Engine") }, { TEXT("/Other/Virtual") }, { TEXT("/Game/Optional"), ERelation::Soft } });
	Add(Snapshot, TEXT("/Game/Reintroduced"), { { TEXT("/Game/Deeper") } });
	Add(Snapshot, TEXT("/Game/Late")).Placement.PlannedChunk = 7;
	Add(Snapshot, TEXT("/Demo/Leaf")).Placement.VerifiedChunk = 2;
	Add(Snapshot, TEXT("/Game/tuning.json"), {}, { { EOrigin::StageAsUFS, TEXT("/Game") } }).Kind = EHotUpdateSourceKind::UFS;
	Snapshot.TraversalOnly.Add({ TEXT("/Game/Bridge"), { { TEXT("/Demo/Leaf") } }, true });
	Snapshot.Exclusions = {
		{ TEXT("/Game/Bridge"), EExclude::External, {} }, { TEXT("/Other/Virtual"), EExclude::NonFile, {} },
		{ TEXT("/Game/Reintroduced"), EExclude::NeverCook, TEXT("/Game") },
		{ TEXT("/Game/Excluded"), EExclude::EditorContent, TEXT("bSkipEditorContent") } };
	FHotUpdateDependencyEvidence Evidence;
	Evidence.StartupRoots.Add(TEXT("/Game/Boot"), TEXT("Startup map"));
	Evidence.UnavailableDeferred.Add(TEXT("/Game/Late"), TEXT("Chunk 7 not installed"));
	Evidence.ExternalProviders.Add(TEXT("/Engine/Provided"), TEXT("Base audit: pakchunk0/record42"));
	Evidence.ExternalProviders.Add(TEXT("/Engine/Unproven"), TEXT("  "));
	for (EPolicy Policy : { EPolicy::IncludeAll, EPolicy::HardOnly, EPolicy::SoftOnly, EPolicy::None })
	{
		const auto Graph = FGraph::Build(Snapshot, Policy, Evidence);
		const bool bHard = Policy == EPolicy::IncludeAll || Policy == EPolicy::HardOnly;
		const auto* Leaf = Graph.FindNode(TEXT("/Demo/Leaf"));
		const auto* Bridge = Graph.FindNode(TEXT("/Game/Bridge"));
		const auto* File = Graph.FindNode(TEXT("/Game/tuning.json"));
		const auto* Boot = Graph.FindNode(TEXT("/Game/Boot"));
		TestTrue(TEXT("Only B entries are selectable. Bridge is queried but not counted as a file"),
			Graph.GetSelectedKeys().Num() == (bHard ? 5 : 2) && Graph.GetStats().UniqueQueries == (bHard ? 5 : 1)
			&& Graph.GetStats().ScannedEntries == 5 && Graph.GetStats().SourceBytes == 55
			&& File && File->Kind == EKind::UFS && File->bReachable && Boot && Boot->Kind == EKind::Project
			&& Boot->StartupReason == TEXT("Startup map") && Bridge && Bridge->Source == ESource::TraversalOnly
			&& Bridge->bReachable == bHard && !Graph.GetSelectedKeys().Contains(TEXT("/Game/Bridge"))
			&& Leaf && Leaf->Kind == EKind::Plugin && Leaf->bReachable == bHard && Leaf->Placement.VerifiedChunk == 2);
		for (const TCHAR* Key : { TEXT("/Memory/Transient"), TEXT("/Script/Engine"), TEXT("/Other/Virtual") })
		{
			const auto* Virtual = Graph.FindNode(Key);
			TestTrue(TEXT("Virtual targets are direct facts only"), Virtual && Virtual->Source == ESource::NonFile
				&& !Virtual->bReachable && Virtual->ParentEdges.Num() == 1 && !Graph.GetSelectedKeys().Contains(Key));
		}
		const auto* Reintroduced = Graph.FindNode(TEXT("/Game/Reintroduced"));
		const auto* Excluded = Graph.FindNode(TEXT("/Game/Excluded"));
		const auto* Late = Graph.FindNode(TEXT("/Game/Late"));
		const auto* Provided = Graph.FindNode(TEXT("/Engine/Provided"));
		const auto* Unproven = Graph.FindNode(TEXT("/Engine/Unproven"));
		TestTrue(TEXT("Root exclusion is not a ban on a later dependency, nor is a chunk number proof"),
			Reintroduced && Reintroduced->Source == ESource::Entry && Reintroduced->Exclusions.Num() == 1
			&& Excluded && Excluded->Source == ESource::Excluded && Excluded->Exclusions.Num() == 1
			&& Late && Late->UnavailableDeferredReason == TEXT("Chunk 7 not installed")
			&& Late->Placement.PlannedChunk == 7 && Late->Placement.VerifiedChunk == INDEX_NONE
			&& Provided && Provided->Kind == EKind::Engine && Provided->ExternalSource == TEXT("Base audit: pakchunk0/record42")
			&& Unproven && Unproven->ExternalSource.IsEmpty() && Unproven->Source == ESource::Missing);
		TArray<FString> Findings;
		for (int32 Index : Graph.GetHardFindings())
		{
			FPath Path;
			const auto& Edge = Graph.GetEdges()[Index];
			Findings.Add(Edge.TargetKey);
			TestTrue(TEXT("Trace the exact hard edge even if policy suppresses it or its parent"),
				Edge.Relation == ERelation::Hard && Graph.FindReferencePath(Index, Path)
				&& Path.Num() == (Edge.TargetKey == TEXT("/Game/Deeper") ? 2 : 1)
				&& Path[0].SourceKey == TEXT("/Game/Boot") && Path.Last() == Edge);
		}
		TestTrue(TEXT("No silent resolution by external claims, no soft-only finding or false re-exclusion"),
			Findings == TArray<FString>({ TEXT("/Engine/Provided"), TEXT("/Engine/Unproven"), TEXT("/Game/Absent"),
				TEXT("/Game/Excluded"), TEXT("/Game/Late"), TEXT("/Game/Deeper") }));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateDependencyIncompleteTest, "HotUpdate.Core.Snapshot.DependencyIncomplete",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateDependencyIncompleteTest::RunTest(const FString& Parameters)
{
	using namespace HotUpdateDependencyTests;
	struct FBrokenSource final : IHotUpdateProjectInputSource
	{
		virtual EHotUpdateInputRegistryState RegistryStep(EHotUpdateInputRegistryStep) override
		{
			return EHotUpdateInputRegistryState::Ready;
		}
		virtual bool ReadSelection(FHotUpdateInputSelection& Out, const FHotUpdateInputControl&, FHotUpdateDiagnostic&) override
		{
			Out.PackageRoots.Add({ TEXT("/Game/Map"), { EOrigin::MapsToCook, TEXT("/Game/Map") } });
			return true;
		}
		virtual FHotUpdatePackageFacts ReadPackage(const FString& Name) override
		{
			FHotUpdatePackageFacts Facts;
			if (Name != TEXT("/Game/Missing"))
			{
				Facts.LocalSourcePath = TEXT("X:/NeverOpened.uasset");
				Facts.bDependenciesComplete = true;
				Facts.HardDependencies.Add(Name == TEXT("/Game/Map") ? TEXT("/Game/Hero") : TEXT("/Game/Missing"));
			}
			return Facts;
		}
	} Source;
	const auto Inputs = FHotUpdateProjectInputCollector::Collect(Source);
	const auto Failed = FHotUpdateSourceSnapshotBuilder::Build({}, Inputs);
	TestTrue(TEXT("Actual A failure leaves no partial files in B"), !Inputs.IsComplete() && !Failed.IsComplete()
		&& Failed.Entries.IsEmpty() && !FGraph::Build(Failed, EPolicy::IncludeAll).IsComplete());
	const auto Trace = FGraph::TraceIncomplete(Inputs, EPolicy::None);
	const auto* Missing = Trace.FindNode(TEXT("/Game/Missing"));
	FPath Path;
	TestTrue(TEXT("Recover diagnostic edges, never a successful scan or file selection"),
		Trace.GetState() == EHotUpdateDependencyState::Incomplete && Trace.GetSelectedKeys().IsEmpty()
		&& Trace.GetStats().ScannedEntries == 0 && Missing && Missing->Source == ESource::Missing
		&& Trace.GetHardFindings().Num() == 1 && Trace.FindReferencePath(Trace.GetHardFindings()[0], Path)
		&& Path.Num() == 2 && Path[0].SourceKey == TEXT("/Game/Map") && Path[0].TargetKey == TEXT("/Game/Hero")
		&& Path[1].TargetKey == TEXT("/Game/Missing"));
	auto Interrupted = Inputs;
	Interrupted.Status = EHotUpdateInputStatus::Cancelled;
	Interrupted.Diagnostics.Reset();
	Interrupted.Packages.RemoveAll([](const auto& Package) { return Package.PackageName == TEXT("/Game/Missing"); });
	const auto Partial = FGraph::TraceIncomplete(Interrupted, EPolicy::IncludeAll);
	const auto* Unqueried = Partial.FindNode(TEXT("/Game/Missing"));
	TestTrue(TEXT("An interrupted query is not proof of a missing package"),
		Unqueried && Unqueried->Source == ESource::Unknown && Partial.GetHardFindings().IsEmpty()
		&& !Partial.IsComplete() && Partial.GetSelectedKeys().IsEmpty());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateDependencyUnknownTest, "HotUpdate.Core.Snapshot.DependencyUnknown",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateDependencyUnknownTest::RunTest(const FString& Parameters)
{
	using namespace HotUpdateDependencyTests;
	FHotUpdateSourceSnapshot Snapshot;
	Snapshot.Status = EHotUpdateInputStatus::Empty;
	TestTrue(TEXT("Known empty is complete"), FGraph::Build(Snapshot, EPolicy::None).IsComplete());
	auto& Legacy = Add(Snapshot, TEXT("/Game/Legacy"));
	Legacy.bSelectionKnown = Legacy.bDependenciesComplete = false;
	Legacy.DirectDependencies.Add({ TEXT("/Game/Untrusted") });
	FHotUpdateDependencyEvidence Today;
	Today.StartupRoots.Add(Legacy.Key, TEXT("Not historical evidence"));
	Today.ExternalProviders.Add(Legacy.Key, TEXT("Today's container list"));
	const auto Graph = FGraph::Build(Snapshot, EPolicy::IncludeAll, Today);
	const auto* Node = Graph.FindNode(Legacy.Key);
	TestTrue(TEXT("No root, leaf certainty or placement invented for old files"),
		Graph.GetState() == EHotUpdateDependencyState::Unknown && Graph.GetRoots().IsEmpty()
		&& Graph.GetSelectedKeys().IsEmpty() && Graph.GetEdges().IsEmpty() && Graph.GetStats().SourceBytes == 11
		&& Graph.GetHardFindings().IsEmpty() && !Graph.FindNode(TEXT("/Game/Untrusted"))
		&& Node && !Node->bSelectionKnown && !Node->bDependenciesComplete && Node->Placement.VerifiedChunk == INDEX_NONE
		&& Node->ExternalSource.IsEmpty());
	Legacy.bSelectionKnown = true;
	Legacy.SelectionReasons.Add({ EOrigin::Explicit, {} });
	const auto Partial = FGraph::Build(Snapshot, EPolicy::HardOnly);
	TestTrue(TEXT("A known root cannot make an unknown dependency list complete"),
		Partial.GetState() == EHotUpdateDependencyState::Unknown && Partial.GetRoots().Num() == 1
		&& Partial.GetEdges().IsEmpty() && Partial.GetHardFindings().IsEmpty());
	Snapshot.Status = EHotUpdateInputStatus::Cancelled;
	const auto Cancelled = FGraph::Build(Snapshot, EPolicy::IncludeAll);
	TestTrue(TEXT("Rejected inputs do not expose partial selections"),
		Cancelled.GetState() == EHotUpdateDependencyState::Incomplete && Cancelled.GetSelectedKeys().IsEmpty());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateDependencyLargeGraphTest, "HotUpdate.Core.Snapshot.DependencyLargeGraph",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateDependencyLargeGraphTest::RunTest(const FString& Parameters)
{
	using namespace HotUpdateDependencyTests;
	// Exponentially many forward paths with a back edge; only one path should ever be materialized.
	constexpr int32 Count = 8193;
	const auto Key = [](int32 Index) { return FString::Printf(TEXT("/Game/N%05d"), Index); };
	FHotUpdateSourceSnapshot Snapshot;
	Snapshot.Entries.Reserve(Count);
	for (int32 Index = 0; Index < Count; ++Index)
	{
		auto& Entry = Add(Snapshot, Key(Index));
		Entry.SourceBytes = 1024 * 1024;
		Entry.DirectDependencies.Add({ Key((Index + 1) % Count) });
		if (Index + 2 < Count)
		{
			Entry.DirectDependencies.Add({ Key(Index + 2) });
		}
	}
	Snapshot.Entries[0].SelectionReasons.Add({ EOrigin::AdditionalDirectory, TEXT("/Game") });
	const auto Graph = FGraph::Build(Snapshot, EPolicy::IncludeAll);
	const auto& Stats = Graph.GetStats();
	const bool bStats = TestTrue(TEXT("One query per key, only direct edges and 64-bit source bytes"), Graph.IsComplete()
		&& Stats.ScannedEntries == Count && Stats.UniqueQueries == Count && Graph.GetSelectedKeys().Num() == Count
		&& Graph.GetEdges().Num() == 2 * Count - 2 && Stats.SourceBytes == int64(Count) * 1024 * 1024
		&& Stats.ElapsedSeconds >= 0.0);
	FPath Path;
	const bool bPath = TestTrue(TEXT("Iterative shortest path on demand, no new source queries"),
		Graph.FindShortestPath(Key(Count - 1), Path) && Path.Num() == (Count - 1) / 2
		&& Path[0].SourceKey == Key(0) && Path.Last().TargetKey == Key(Count - 1) && Stats.UniqueQueries == Count);
	if (bStats && bPath)
	{
		AddInfo(FString::Printf(TEXT("DependencyLargeGraph: ScannedEntries=%d UniqueQueries=%d Edges=%d SourceBytes=%lld ElapsedSeconds=%.9f PathLength=%d"),
			Stats.ScannedEntries, Stats.UniqueQueries, Graph.GetEdges().Num(), Stats.SourceBytes, Stats.ElapsedSeconds, Path.Num()));
	}
	return true;
}

#endif
