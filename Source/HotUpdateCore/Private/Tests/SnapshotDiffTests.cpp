// Copyright czm. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS

#include "Diff/SnapshotDiff.h"
#include "Algo/Reverse.h"
#include "Misc/AutomationTest.h"

namespace HotUpdateDiffTests
{
	using HotUpdateDiff::CompareSnapshots;
	using EStatus = EHotUpdateDiffStatus;
	using EFact = EHotUpdateMissingFact;
	using EOrigin = EHotUpdateInputOrigin;
	using ERelation = EHotUpdateSourceRelation;
	static const FString Map = TEXT("/Game/Test/Map");
	static const FString Hero = TEXT("/Game/Test/Hero");
	static const FString Body = TEXT("/Game/Test/Body");
	static const FString Icon = TEXT("/Game/Test/Icon");
	static const FString File = TEXT("/Game/Test/tuning.json");

	static FHotUpdateSourceEntry& Add(FHotUpdateSourceSnapshot& Snapshot, const FString& Key, const TCHAR* Hash, int64 Size)
	{
		auto& Entry = Snapshot.Entries.AddDefaulted_GetRef();
		Entry.Key = Key;
		Entry.SourceHash = Hash;
		Entry.SourceBytes = Size;
		Entry.bSelectionKnown = Entry.bDependenciesComplete = true;
		return Entry;
	}

	static FHotUpdateSourceSnapshot Sample(int32 Patch)
	{
		FHotUpdateSourceSnapshot S;
		S.Status = EHotUpdateInputStatus::Ready;
		S.ScopeDigest = TEXT("original");
		auto& Root = Add(S, Map, TEXT("m1"), 10);
		Root.SelectionReasons.Add({ EOrigin::MapsToCook, Map });
		Root.DirectDependencies.Add({ Hero });
		auto& Player = Add(S, Hero, Patch ? TEXT("h2") : TEXT("h1"), Patch ? 16 : 20);
		Player.DirectDependencies.Add({ Body });
		if (Patch)
		{
			Player.DirectDependencies.Add({ Icon, ERelation::Soft });
			Add(S, Icon, TEXT("i1"), 6).SelectionReasons.Add({ EOrigin::AlwaysCook, TEXT("/Game/Test") });
		}
		Add(S, Body, TEXT("b1"), 12);
		auto& UFS = Add(S, File, Patch == 2 ? TEXT("t2") : TEXT("t1"), Patch == 2 ? 9 : 8);
		UFS.Kind = EHotUpdateSourceKind::UFS;
		UFS.SelectionReasons.Add({ EOrigin::StageAsUFS, TEXT("/Game/Test") });
		return S;
	}

	static TArray<FString> Keys(const TArray<FHotUpdateSnapshotChange>& Changes)
	{
		TArray<FString> Result;
		for (const auto& Change : Changes)
		{
			Result.Add(Change.Key);
		}
		return Result;
	}

	static bool Has(const FHotUpdateSnapshotDiff& Diff, FName Code, const FString& Key = {})
	{
		return Diff.Diagnostics.ContainsByPredicate([&](const auto& D) { return D.Code == Code && D.ResourceKey == Key; });
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateDiffSamplesTest, "HotUpdate.Core.Diff.SourceSets",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateDiffSamplesTest::RunTest(const FString& Parameters)
{
	using namespace HotUpdateDiffTests;
	const auto Base = Sample(0);
	const auto First = Sample(1);
	auto Latest = Sample(2);
	const auto Graph = FHotUpdateDependencyGraph::Build(First, EHotUpdateBuildDependency::IncludeAll);
	FHotUpdateDiffOptions Options;
	Options.CurrentGraph = &Graph;
	const auto A = CompareSnapshots(Base, First, Options);
	TestTrue(TEXT("K2 first patch; no Body in changed bytes or Cook"), A.Status == EStatus::Ready
		&& Keys(A.Added) == TArray<FString>({ Icon }) && Keys(A.Modified) == TArray<FString>({ Hero })
		&& Keys(A.Unchanged) == TArray<FString>({ Body, Map, File }) && A.Deleted.IsEmpty()
		&& A.SourceBytesToPack == 22 && A.SourceBytesDelta == 2 && A.EstimatedCookPackages == 2);
	TestTrue(TEXT("Changed dependency content suggests direct parent review only"),
		A.DependencyChanged == TArray<FString>({ Hero }) && A.CookReview == TArray<FString>({ Map }));
	TestTrue(TEXT("Source details, shortest path, root and selection rule"), A.Modified.Num() == 1 && A.Added.Num() == 1
		&& A.Modified[0].OldHash == TEXT("h1") && A.Modified[0].NewHash == TEXT("h2")
		&& A.Modified[0].OldSize == 20 && A.Modified[0].NewSize == 16 && A.Modified[0].Reason == TEXT("HashChanged")
		&& A.Modified[0].bPathKnown && A.Modified[0].Path.Num() == 1 && A.Modified[0].Path[0].SourceKey == Map
		&& A.Modified[0].Path[0].TargetKey == Hero && A.Modified[0].SelectionReasons == Base.Entries[0].SelectionReasons
		&& A.Added[0].bPathKnown && A.Added[0].Path.IsEmpty() && A.Added[0].Reason == TEXT("Added")
		&& A.Added[0].OldHash.IsEmpty() && A.Added[0].NewSize == 6);
	const auto B = CompareSnapshots(First, Latest);
	TestTrue(TEXT("K2 UFS only"), B.Status == EStatus::Ready && B.Added.IsEmpty() && B.Deleted.IsEmpty()
		&& Keys(B.Modified) == TArray<FString>({ File }) && Keys(B.Unchanged) == TArray<FString>({ Body, Hero, Icon, Map })
		&& B.SourceBytesToPack == 9 && B.SourceBytesDelta == 1 && B.EstimatedCookPackages == 0);
	Algo::Reverse(Latest.Entries);
	const auto C = CompareSnapshots(Base, Latest);
	TestTrue(TEXT("K2 direct, sorted independently of input"), C.Status == EStatus::Ready && C.Deleted.IsEmpty()
		&& Keys(C.Added) == TArray<FString>({ Icon }) && Keys(C.Modified) == TArray<FString>({ Hero, File })
		&& Keys(C.Unchanged) == TArray<FString>({ Body, Map })
		&& C.SourceBytesToPack == 31 && C.SourceBytesDelta == 3 && C.EstimatedCookPackages == 2);
	const auto Same = CompareSnapshots(First, First);
	TestTrue(TEXT("Genuine no-op"), Same.Status == EStatus::NoChanges && Has(Same, TEXT("NoChanges"))
		&& Keys(Same.Unchanged) == TArray<FString>({ Body, Hero, Icon, Map, File }) && Same.SourceBytesToPack == 0);
	auto Legacy = Base;
	Legacy.Entries[0].Key += TEXT(".umap");
	Legacy.Entries[1].Key += TEXT(".uasset");
	Legacy.Entries[1].bDependenciesComplete = false;
	const auto Normalized = CompareSnapshots(Legacy, First);
	TestTrue(TEXT("Package aliases match, UFS keeps its extension"), Keys(Normalized.Modified) == Keys(A.Modified)
		&& Keys(Normalized.Unchanged) == Keys(A.Unchanged) && Keys(Normalized.Added) == Keys(A.Added)
		&& Normalized.Status == EStatus::Ready && Normalized.DependencyUnknown == TArray<FString>({ Hero }));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateDiffMissingTest, "HotUpdate.Core.Diff.MissingEvidence",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateDiffMissingTest::RunTest(const FString& Parameters)
{
	using namespace HotUpdateDiffTests;
	auto Base = Sample(0);
	auto Current = Base;
	Current.Entries.Pop();
	const auto Unverified = CompareSnapshots(Base, Current);
	TestTrue(TEXT("Same scope is not proof of deletion"), Unverified.Status == EStatus::Blocked
		&& Has(Unverified, TEXT("IncompleteScan"), File) && Unverified.Deleted.IsEmpty()
		&& Keys(Unverified.Unknown) == TArray<FString>({ File }));
	FHotUpdateDiffOptions Options;
	Options.Missing.Add(File, { EFact::ConfirmedDeleted, TEXT("verified") });
	const auto Only = CompareSnapshots(Base, Current, Options);
	TestTrue(TEXT("Only deletion is not a no-op"), Only.Status == EStatus::Blocked && Only.Added.IsEmpty()
		&& Only.Modified.IsEmpty() && Keys(Only.Deleted) == TArray<FString>({ File })
		&& Has(Only, TEXT("DeletionUnsupported"), File) && Only.SourceBytesToPack == 0 && Only.SourceBytesDelta == -8);
	const FString Renamed = TEXT("/Game/Test/other.json");
	Add(Current, Renamed, TEXT("t1"), 8).Kind = EHotUpdateSourceKind::UFS;
	Current.Entries[1].SourceHash = TEXT("changed");
	const auto Mixed = CompareSnapshots(Base, Current, Options);
	TestTrue(TEXT("Mixed deletion, rename is only a hint"), Mixed.Status == EStatus::Blocked
		&& Has(Mixed, TEXT("DeletionUnsupported"), File) && Has(Mixed, TEXT("PossibleRename"), File)
		&& Keys(Mixed.Deleted) == TArray<FString>({ File }) && Keys(Mixed.Added) == TArray<FString>({ Renamed })
		&& Keys(Mixed.Modified) == TArray<FString>({ Hero }) && Mixed.SourceBytesToPack == 28
		&& Mixed.SourceBytesDelta == 0 && Mixed.EstimatedCookPackages == 1);
	Base.ScopeDigest.Reset();
	Current.Entries.SetNum(1);
	Options.Missing.Add(Body, { EFact::OutOfScope, TEXT("whitelist") });
	Options.Missing.Add(Hero, { EFact::Unknown, TEXT("locked") });
	const auto Legacy = CompareSnapshots(Base, Current, Options);
	TestTrue(TEXT("Three independent facts without a historical scope digest"), Legacy.Status == EStatus::Blocked
		&& Keys(Legacy.OutOfScope) == TArray<FString>({ Body }) && Has(Legacy, TEXT("ScopeChanged"), Body)
		&& Legacy.OutOfScope[0].Detail == TEXT("whitelist") && Legacy.OutOfScope[0].Path.Num() == 2
		&& Keys(Legacy.Deleted) == TArray<FString>({ File }) && Has(Legacy, TEXT("DeletionUnsupported"), File)
		&& Keys(Legacy.Unknown) == TArray<FString>({ Hero }) && Has(Legacy, TEXT("IncompleteScan"), Hero)
		&& Legacy.Unknown[0].Detail == TEXT("locked") && Legacy.SourceBytesDelta == -8);
	const auto Restored = CompareSnapshots(Base, Sample(0), Options);
	TestTrue(TEXT("Restoring the original range supersedes stale missing-key evidence"),
		Restored.Status == EStatus::NoChanges && Restored.Unchanged.Num() == 4 && Restored.Deleted.IsEmpty());
	Options.bHistoryOnly = true;
	const auto History = CompareSnapshots(Base, Current, Options);
	TestTrue(TEXT("Same inputs, historical difference is not permission to publish"),
		History.Status == EStatus::Compared && Keys(History.Deleted) == TArray<FString>({ Body, Hero, File })
		&& Keys(History.Unchanged) == TArray<FString>({ Map }) && History.Unknown.IsEmpty() && History.OutOfScope.IsEmpty());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateDiffScanTest, "HotUpdate.Core.Diff.ScopeAndScan",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateDiffScanTest::RunTest(const FString& Parameters)
{
	using namespace HotUpdateDiffTests;
	const auto Base = Sample(0);
	auto Current = Base;
	Current.Entries.RemoveAt(2);
	Current.ScopeDigest = TEXT("narrow");
	Current.Exclusions.Add({ Body, EHotUpdateInputExclusion::NeverCook, TEXT("/Game/Test") });
	const auto Excluded = CompareSnapshots(Base, Current);
	TestTrue(TEXT("Excluded, not deleted"), Excluded.Status == EStatus::Blocked && Excluded.Deleted.IsEmpty()
		&& Keys(Excluded.OutOfScope) == TArray<FString>({ Body }) && Has(Excluded, TEXT("ScopeChanged"), Body)
		&& Excluded.OutOfScope[0].Detail.Contains(TEXT("/Game/Test")));
	Current = Base;
	Current.Diagnostics.Add({ TEXT("FileHashFailed"), EHotUpdateDiagnosticSeverity::Error, TEXT("SourceSnapshot"),
		File, TEXT("locked"), TEXT("retry") });
	const auto Failed = CompareSnapshots(Base, Current);
	TestTrue(TEXT("An error with equal keys blocks"), Failed.Status == EStatus::Blocked && !Has(Failed, TEXT("NoChanges"))
		&& Has(Failed, TEXT("FileHashFailed"), File) && Has(Failed, TEXT("IncompleteScan"), File));
	Current.Diagnostics.Reset();
	Current.Status = EHotUpdateInputStatus::Incomplete;
	TestTrue(TEXT("An incomplete baseline or scan with equal keys also blocks"),
		CompareSnapshots(Base, Current).Status == EStatus::Blocked && CompareSnapshots(Current, Base).Status == EStatus::Blocked);
	Current.Entries.Pop();
	FHotUpdateDiffOptions Options;
	Options.Missing.Add(File, { EFact::ConfirmedDeleted, TEXT("stale") });
	const auto Partial = CompareSnapshots(Base, Current, Options);
	TestTrue(TEXT("Truncated scan invalidates deletion evidence"), Partial.Status == EStatus::Blocked
		&& Keys(Partial.Unknown) == TArray<FString>({ File }) && Has(Partial, TEXT("IncompleteScan"), File)
		&& Partial.Deleted.IsEmpty());
	Current = Base;
	Current.Status = EHotUpdateInputStatus::Empty;
	TestTrue(TEXT("Contradictory scan metadata cannot be a no-op"), CompareSnapshots(Base, Current).Status == EStatus::Blocked);
	Current.Status = EHotUpdateInputStatus::UFSOnly;
	TestTrue(TEXT("UFS-only cannot contain packages"), CompareSnapshots(Base, Current).Status == EStatus::Blocked);
	Current = Base;
	const auto Graph = FHotUpdateDependencyGraph::Build(Current, EHotUpdateBuildDependency::IncludeAll);
	Options.CurrentGraph = &Graph;
	Current.Entries[1].DirectDependencies.Reset();
	TestTrue(TEXT("Same key count, stale graph must not hide a missing edge"),
		CompareSnapshots(Base, Current, Options).Status == EStatus::Blocked);
	Current = Base;
	Current.Entries[0].Key = TEXT("/Game/Test/Other");
	TestTrue(TEXT("Same count is not the same key set"), CompareSnapshots(Current, Current, Options).Status == EStatus::Blocked);
	Current = Sample(1);
	Add(Current, Icon, TEXT("other"), 900);
	const auto Collision = CompareSnapshots(Base, Current);
	TestTrue(TEXT("Conflicting key blocks instead of counting it twice"), Collision.Status == EStatus::Blocked
		&& Has(Collision, TEXT("KeyConflict"), Icon) && Keys(Collision.Added) == TArray<FString>({ Icon })
		&& Collision.EstimatedCookPackages == 2);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateDiffEdgesTest, "HotUpdate.Core.Diff.DependencyReview",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateDiffEdgesTest::RunTest(const FString& Parameters)
{
	using namespace HotUpdateDiffTests;
	auto Base = Sample(1);
	auto Current = Base;
	auto& Edges = Current.Entries[1].DirectDependencies;
	Algo::Reverse(Edges);
	Edges.Add({ Body });
	const auto Stable = CompareSnapshots(Base, Current);
	TestTrue(TEXT("Set of typed edges, not enumeration order"), Stable.DependencyChanged.IsEmpty() && Stable.CookReview.IsEmpty());
	Edges[0].Relation = ERelation::Hard;
	const auto Review = CompareSnapshots(Base, Current);
	TestTrue(TEXT("A soft-to-hard change is not a source edit"), Review.DependencyChanged == TArray<FString>({ Hero })
		&& Has(Review, TEXT("DependencyChanged"), Hero) && Review.CookReview.Contains(Hero)
		&& Review.Modified.IsEmpty() && Review.Unchanged.Num() == 5 && Review.EstimatedCookPackages == 0);
	Base.Entries[1].bDependenciesComplete = false;
	const auto Unknown = CompareSnapshots(Base, Current);
	TestTrue(TEXT("Unknown history is not an empty list"), Unknown.Status == EStatus::NoChanges
		&& Unknown.DependencyChanged.IsEmpty() && Unknown.DependencyUnknown == TArray<FString>({ Hero })
		&& Unknown.CookReview.IsEmpty());
	auto EditedBody = Current;
	EditedBody.Entries[3].SourceHash = TEXT("b2");
	const auto Legacy = CompareSnapshots(Base, EditedBody);
	TestTrue(TEXT("A known current dependency changed content even when its historical edge is unknown"),
		Legacy.DependencyChanged.IsEmpty() && Legacy.DependencyUnknown == TArray<FString>({ Hero })
		&& Legacy.CookReview == TArray<FString>({ Hero }) && Keys(Legacy.Modified) == TArray<FString>({ Body }));
	FHotUpdateDiffOptions Options;
	Options.bCookConditionsChanged = true;
	const auto Cook = CompareSnapshots(Current, Current, Options);
	TestTrue(TEXT("Review packages only, never automatically repack or Cook"),
		Cook.CookReview == TArray<FString>({ Body, Hero, Icon, Map }) && Cook.EstimatedCookPackages == 0
		&& Cook.SourceBytesToPack == 0 && Cook.Modified.IsEmpty());
	return true;
}

#endif
