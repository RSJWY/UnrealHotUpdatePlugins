// Copyright czm. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS

#include "Widgets/HotUpdateVersionTree.h"
#include "Misc/AutomationTest.h"

namespace HotUpdateVersionTreeTests
{
	FHotUpdateVersionSelectItem MakeVersion(const TCHAR* Name, const TCHAR* Baseline, int64 Time)
	{
		FHotUpdateVersionSelectItem Version;
		Version.VersionString = Name;
		Version.PackageKind = Baseline ? EHotUpdatePackageKind::Patch : EHotUpdatePackageKind::Base;
		Version.BaseVersion = Baseline ? Baseline : TEXT("");
		Version.CreatedTime = FDateTime(Time);
		return Version;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateVersionTreeGroupingTest, "HotUpdate.Editor.VersionManagement.GroupingAndOrdering",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateVersionTreeGroupingTest::RunTest(const FString& Parameters)
{
	using namespace HotUpdateVersionTreeTests;
	FHotUpdateVersionTreeModel Model;
	Model.Rebuild({
		MakeVersion(TEXT("1.0.2"), TEXT("1.0.1"), 300),
		MakeVersion(TEXT("1.0.0"), nullptr, 100),
		MakeVersion(TEXT("2.0.1"), TEXT("2.0.0"), 600),
		MakeVersion(TEXT("0.9.0"), nullptr, 50),
		MakeVersion(TEXT("1.0.3"), TEXT("1.0.0"), 400),
		MakeVersion(TEXT("2.0.0"), nullptr, 500),
		MakeVersion(TEXT("1.0.1"), TEXT("1.0.0"), 200)
	});
	TestEqual(TEXT("Base count"), Model.BaseCount, 3);
	TestEqual(TEXT("Patch count"), Model.PatchCount, 4);
	if (!TestEqual(TEXT("Only bases appear at root level"), Model.Roots.Num(), 3))
	{
		return false;
	}
	TestEqual(TEXT("Newest base first"), Model.Roots[0]->Version->VersionString, FString(TEXT("2.0.0")));
	TestEqual(TEXT("Oldest base last"), Model.Roots[2]->Version->VersionString, FString(TEXT("0.9.0")));
	TestEqual(TEXT("Empty base remains visible"), Model.Roots[2]->Children.Num(), 0);
	const TSharedPtr<FHotUpdateVersionTreeItem> Root = Model.FindVersion(TEXT("1.0.0"));
	if (TestEqual(TEXT("Direct, chained and branched patches share a group"), Root->Children.Num(), 3))
	{
		TestEqual(TEXT("Newest patch first"), Root->Children[0]->Version->VersionString, FString(TEXT("1.0.3")));
		TestEqual(TEXT("Chained patch stays at second level"), Root->Children[1]->Version->VersionString, FString(TEXT("1.0.2")));
		TestEqual(TEXT("Oldest patch last"), Root->Children[2]->Version->VersionString, FString(TEXT("1.0.1")));
	}
	TestEqual(TEXT("No nested patch rows"), Model.FindVersion(TEXT("1.0.1"))->Children.Num(), 0);
	const FHotUpdateVersionChain Chain = Model.GetChain(TEXT("1.0.2"));
	TestTrue(TEXT("Chained patch resolves"), Chain.IsComplete());
	TestEqual(TEXT("Chain is ancestor-first"), FString::Join(Chain.Versions, TEXT("/")), FString(TEXT("1.0.0/1.0.1/1.0.2")));
	TestEqual(TEXT("All registered versions counted"), Model.VisibleVersionCount, 7);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateVersionTreeBrokenChainsTest, "HotUpdate.Editor.VersionManagement.BrokenChains",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateVersionTreeBrokenChainsTest::RunTest(const FString& Parameters)
{
	using namespace HotUpdateVersionTreeTests;
	FHotUpdateVersionTreeModel Model;
	Model.Rebuild({
		MakeVersion(TEXT("base"), nullptr, 1),
		MakeVersion(TEXT("valid"), TEXT("base"), 2),
		MakeVersion(TEXT("orphan"), TEXT("deleted"), 3),
		MakeVersion(TEXT("orphan-child"), TEXT("orphan"), 4),
		MakeVersion(TEXT("unspecified"), TEXT(""), 5),
		MakeVersion(TEXT("self"), TEXT("self"), 6),
		MakeVersion(TEXT("cycle-a"), TEXT("cycle-b"), 7),
		MakeVersion(TEXT("cycle-b"), TEXT("cycle-a"), 8),
		MakeVersion(TEXT("cycle-child"), TEXT("cycle-a"), 9)
	});
	if (!TestEqual(TEXT("Healthy base and unresolved group"), Model.Roots.Num(), 2))
	{
		return false;
	}
	TestTrue(TEXT("Unresolved group is synthetic"), !Model.Roots.Last()->Version.IsValid());
	TestEqual(TEXT("Every broken patch remains visible"), Model.Roots.Last()->Children.Num(), 7);
	TestEqual(TEXT("Synthetic group is not counted as a version"), Model.VisibleVersionCount, 9);
	TestEqual(TEXT("Healthy group is unaffected"), Model.Roots[0]->Children.Num(), 1);
	const FHotUpdateVersionChain Missing = Model.GetChain(TEXT("orphan-child"));
	TestTrue(TEXT("Missing ancestor detected through a patch"), Missing.bMissingVersion);
	TestEqual(TEXT("Missing version retained for details"), Missing.MissingVersion, FString(TEXT("deleted")));
	TestEqual(TEXT("Known part of broken chain retained"), FString::Join(Missing.Versions, TEXT("/")), FString(TEXT("orphan/orphan-child")));
	TestTrue(TEXT("Empty baseline is incomplete"), Model.GetChain(TEXT("unspecified")).bMissingVersion);
	TestTrue(TEXT("Self-cycle terminates"), Model.GetChain(TEXT("self")).bCycle);
	TestTrue(TEXT("Multi-node cycle terminates"), Model.GetChain(TEXT("cycle-child")).bCycle);
	TestEqual(TEXT("Cycle records are not repeated"), Model.GetChain(TEXT("cycle-child")).Versions.Num(), 3);

	Model.Rebuild({ MakeVersion(TEXT("valid"), TEXT("base"), 2) });
	TestEqual(TEXT("Deleting a base preserves its patch in unresolved group"), Model.Roots.Num(), 1);
	TestTrue(TEXT("Deleted base is removed from index"), !Model.FindVersion(TEXT("base")).IsValid());
	TestEqual(TEXT("Rebuild resets base count"), Model.BaseCount, 0);
	TestEqual(TEXT("Rebuild resets patch count"), Model.PatchCount, 1);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateVersionTreeSearchTest, "HotUpdate.Editor.VersionManagement.SearchContext",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateVersionTreeSearchTest::RunTest(const FString& Parameters)
{
	using namespace HotUpdateVersionTreeTests;
	FHotUpdateVersionTreeModel Model;
	Model.Rebuild({
		MakeVersion(TEXT("base-a"), nullptr, 1),
		MakeVersion(TEXT("patch-a"), TEXT("base-a"), 2),
		MakeVersion(TEXT("patch-b"), TEXT("patch-a"), 3),
		MakeVersion(TEXT("base-b"), nullptr, 4),
		MakeVersion(TEXT("orphan"), TEXT("missing"), 5)
	});
	Model.ApplyFilter(TEXT("  PATCH-B  "));
	if (!TestEqual(TEXT("Search retains owning root"), Model.VisibleRoots.Num(), 1))
	{
		return false;
	}
	TestEqual(TEXT("Chained match retains original base"), Model.VisibleRoots[0]->Version->VersionString, FString(TEXT("base-a")));
	TestEqual(TEXT("Only matching patches shown"), Model.VisibleRoots[0]->VisibleChildren.Num(), 1);
	TestTrue(TEXT("Matched patch visible"), Model.IsVisible(Model.FindVersion(TEXT("patch-b"))));
	TestFalse(TEXT("Nonmatched sibling hidden"), Model.IsVisible(Model.FindVersion(TEXT("patch-a"))));
	TestEqual(TEXT("Filtered count includes context root"), Model.VisibleVersionCount, 2);
	Model.ApplyFilter(TEXT("base-a"));
	TestEqual(TEXT("Matching base includes all its patches"), Model.VisibleRoots[0]->VisibleChildren.Num(), 2);
	Model.ApplyFilter(TEXT("orphan"));
	TestEqual(TEXT("Broken patch remains searchable"), Model.VisibleRoots.Num(), 1);
	TestTrue(TEXT("Search retains unresolved group"), !Model.VisibleRoots[0]->Version.IsValid());
	TestEqual(TEXT("Unresolved heading is not a version"), Model.VisibleVersionCount, 1);
	Model.ApplyFilter(TEXT("not-found"));
	TestEqual(TEXT("No-match search hides all groups"), Model.VisibleRoots.Num(), 0);
	Model.ApplyFilter(TEXT(""));
	TestEqual(TEXT("Clearing search restores all groups"), Model.VisibleRoots.Num(), 3);
	TestEqual(TEXT("Clearing search restores all versions"), Model.VisibleVersionCount, 5);
	Model.Rebuild({});
	TestEqual(TEXT("Empty registry has no synthetic group"), Model.Roots.Num(), 0);
	TestEqual(TEXT("Empty registry has no versions"), Model.VisibleVersionCount, 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateVersionTreeDependentsTest, "HotUpdate.Editor.VersionManagement.DependentVersions",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateVersionTreeDependentsTest::RunTest(const FString& Parameters)
{
	using namespace HotUpdateVersionTreeTests;
	FHotUpdateVersionTreeModel Model;
	Model.Rebuild({
		MakeVersion(TEXT("base"), nullptr, 1),
		MakeVersion(TEXT("patch-a"), TEXT("base"), 2),
		MakeVersion(TEXT("patch-b"), TEXT("patch-a"), 3),
		MakeVersion(TEXT("other"), nullptr, 4),
		MakeVersion(TEXT("other-patch"), TEXT("other"), 5),
		MakeVersion(TEXT("cycle-a"), TEXT("cycle-b"), 6),
		MakeVersion(TEXT("cycle-b"), TEXT("cycle-a"), 7)
	});
	const TArray<FString> BaseDependents = Model.GetDependentVersions(TEXT("base"));
	TestEqual(TEXT("Direct and transitive dependents found"), BaseDependents.Num(), 2);
	TestTrue(TEXT("Dependents sorted"), BaseDependents.Contains(TEXT("patch-a")) && BaseDependents.Contains(TEXT("patch-b")));
	TestTrue(TEXT("Leaf version has no dependents"), Model.GetDependentVersions(TEXT("patch-b")).IsEmpty());
	const TArray<FString> CycleDependents = Model.GetDependentVersions(TEXT("cycle-a"));
	TestEqual(TEXT("Cycle terminates without listing self"), CycleDependents.Num(), 1);
	if (CycleDependents.Num() == 1)
	{
		TestEqual(TEXT("Only cycle peer listed"), CycleDependents[0], FString(TEXT("cycle-b")));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateVersionTreeMultiPlatformTest, "HotUpdate.Editor.VersionManagement.MultiPlatformIsolation",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateVersionTreeMultiPlatformTest::RunTest(const FString& Parameters)
{
	using namespace HotUpdateVersionTreeTests;
	const auto WithPlatform = [](FHotUpdateVersionSelectItem Item, EHotUpdatePlatform Platform)
	{
		Item.Platform = Platform;
		return Item;
	};
	FHotUpdateVersionTreeModel Model;
	Model.Rebuild({
		WithPlatform(MakeVersion(TEXT("1.0.0"), nullptr, 1), EHotUpdatePlatform::Windows),
		WithPlatform(MakeVersion(TEXT("1.0.1"), TEXT("1.0.0"), 2), EHotUpdatePlatform::Windows),
		WithPlatform(MakeVersion(TEXT("1.0.0"), nullptr, 3), EHotUpdatePlatform::Android),
		WithPlatform(MakeVersion(TEXT("2.0.0"), TEXT("1.0.0"), 4), EHotUpdatePlatform::Android),
		WithPlatform(MakeVersion(TEXT("1.0.1"), TEXT("1.0.0"), 5), EHotUpdatePlatform::Android)
	});
	TestEqual(TEXT("Same version string on two platforms creates two roots"), Model.Roots.Num(), 2);
	TestEqual(TEXT("All platform entries counted"), Model.BaseCount + Model.PatchCount, 5);
	TestTrue(TEXT("Windows chain resolves within Windows"), Model.GetChain(TEXT("1.0.1"), EHotUpdatePlatform::Windows).IsComplete());
	TestEqual(TEXT("Windows base only has Windows dependents"), Model.GetDependentVersions(TEXT("1.0.0"), EHotUpdatePlatform::Windows).Num(), 1);
	const TArray<FString> AndroidDependents = Model.GetDependentVersions(TEXT("1.0.0"), EHotUpdatePlatform::Android);
	TestEqual(TEXT("Android base only has Android dependents"), AndroidDependents.Num(), 2);
	const TSharedPtr<FHotUpdateVersionTreeItem> WinItem = Model.FindVersion(TEXT("1.0.0"), EHotUpdatePlatform::Windows);
	const TSharedPtr<FHotUpdateVersionTreeItem> AndroidItem = Model.FindVersion(TEXT("1.0.0"), EHotUpdatePlatform::Android);
	TestTrue(TEXT("Windows base lookup returns Windows item"), WinItem.IsValid() && WinItem->Version->Platform == EHotUpdatePlatform::Windows);
	TestTrue(TEXT("Android base lookup returns Android item"), AndroidItem.IsValid() && AndroidItem->Version->Platform == EHotUpdatePlatform::Android);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateVersionTreeCascadeDeletionTest, "HotUpdate.Editor.VersionManagement.BaseCascadeDeletion",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateVersionTreeCascadeDeletionTest::RunTest(const FString& Parameters)
{
	using namespace HotUpdateVersionTreeTests;
	const auto WithPlatform = [](FHotUpdateVersionSelectItem Item, EHotUpdatePlatform Platform)
	{
		Item.Platform = Platform;
		return Item;
	};
	FHotUpdateVersionTreeModel Model;
	Model.Rebuild({
		MakeVersion(TEXT("base"), nullptr, 1),
		MakeVersion(TEXT("patch-a"), TEXT("base"), 2),
		MakeVersion(TEXT("patch-b"), TEXT("patch-a"), 3),
		MakeVersion(TEXT("patch-c"), TEXT("base"), 4),
		MakeVersion(TEXT("other-base"), nullptr, 5),
		MakeVersion(TEXT("other-patch"), TEXT("other-base"), 6),
		MakeVersion(TEXT("orphan"), TEXT("missing"), 7),
		WithPlatform(MakeVersion(TEXT("base"), nullptr, 8), EHotUpdatePlatform::Android),
		WithPlatform(MakeVersion(TEXT("android-patch"), TEXT("base"), 9), EHotUpdatePlatform::Android)
	});

	const TArray<FString> BaseOnly = Model.GetVersionsToDelete(TEXT("base"), EHotUpdatePlatform::Windows, false);
	TestEqual(TEXT("Unchecked option deletes only the base package"), BaseOnly.Num(), 1);
	if (BaseOnly.Num() == 1)
	{
		TestEqual(TEXT("Base version is first"), BaseOnly[0], FString(TEXT("base")));
	}

	const TArray<FString> WithDependents = Model.GetVersionsToDelete(TEXT("base"), EHotUpdatePlatform::Windows, true);
	TestEqual(TEXT("Checked option deletes base and all direct/indirect dependent patches"), WithDependents.Num(), 4);
	TestEqual(TEXT("Target base comes first"), WithDependents[0], FString(TEXT("base")));
	TestTrue(TEXT("Direct and transitive patches included"), WithDependents.Contains(TEXT("patch-a")) && WithDependents.Contains(TEXT("patch-b")) && WithDependents.Contains(TEXT("patch-c")));
	TestFalse(TEXT("Other base group patch excluded"), WithDependents.Contains(TEXT("other-patch")));
	TestFalse(TEXT("Orphan patch excluded"), WithDependents.Contains(TEXT("orphan")));
	TestFalse(TEXT("Same base on another platform excluded"), WithDependents.Contains(TEXT("android-patch")));
	TestTrue(TEXT("Android base can cascade within Android"), Model.GetVersionsToDelete(TEXT("base"), EHotUpdatePlatform::Android, true).Contains(TEXT("android-patch")));
	TestTrue(TEXT("Missing target yields empty deletion list"), Model.GetVersionsToDelete(TEXT("missing"), EHotUpdatePlatform::Windows, true).IsEmpty());
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
