// Copyright czm. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS

#include "Assets/ProjectInputCollector.h"
#include "Async/Async.h"
#include "HAL/PlatformProcess.h"
#include "Misc/AutomationTest.h"
#include "Snapshot/SourceSnapshot.h"

namespace HotUpdateInputTests
{
	using EOrigin = EHotUpdateInputOrigin;
	using EStatus = EHotUpdateInputStatus;
	using ERegistry = EHotUpdateInputRegistryState;
	using EStep = EHotUpdateInputRegistryStep;

	/** 不依赖磁盘、模块或真实注册表。未提供的包不能冒充依赖为空的叶节点。 */
	struct FMemorySource final : IHotUpdateProjectInputSource
	{
		FHotUpdateInputSelection Selection;
		TMap<FString, FHotUpdatePackageFacts> Facts;
		TMap<FString, int32> Queries;
		int32 Starts = 0;
		int32 Ticks = 0;
		int32 Selections = 0;
		ERegistry Initial = ERegistry::Ready;
		ERegistry AfterTick = ERegistry::Ready;
		ERegistry Final = ERegistry::Ready;
		bool bSlowStart = false;
		bool bFailSelection = false;

		FHotUpdatePackageFacts& Add(const FString& Name)
		{
			FHotUpdatePackageFacts& Data = Facts.FindOrAdd(Name);
			Data.LocalSourcePath = TEXT("X:/Content") + Name + TEXT(".uasset");
			Data.bDependenciesComplete = true;
			return Data;
		}

		virtual ERegistry RegistryStep(EStep Step) override
		{
			if (Step == EStep::Begin)
			{
				++Starts;
				if (bSlowStart)
				{
					FPlatformProcess::SleepNoStats(0.02f);
				}
				return Initial;
			}
			if (Step == EStep::Tick)
			{
				++Ticks;
				return AfterTick;
			}
			return Final;
		}

		virtual bool ReadSelection(FHotUpdateInputSelection& Out, const FHotUpdateInputControl& Control,
			FHotUpdateDiagnostic& Error) override
		{
			++Selections;
			if (bFailSelection)
			{
				Error.Code = TEXT("DirectoryReadFailed");
				Error.ResourceKey = TEXT("Test");
				return false;
			}
			Out = Selection;
			return true;
		}

		virtual FHotUpdatePackageFacts ReadPackage(const FString& Name) override
		{
			++Queries.FindOrAdd(Name);
			return Facts.FindRef(Name);
		}
	};

	static bool HasError(const FHotUpdateProjectInputs& Inputs, FName Code, const FString& Key)
	{
		return !Inputs.IsComplete() && Inputs.Diagnostics.ContainsByPredicate([&](const FHotUpdateDiagnostic& Error)
		{
			return Error.Code == Code && Error.ResourceKey == Key && Error.Severity == EHotUpdateDiagnosticSeverity::Error;
		});
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateInputScopeTest, "HotUpdate.Core.Snapshot.Input.Memory.DefaultScope",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateInputScopeTest::RunTest(const FString& Parameters)
{
	using namespace HotUpdateInputTests;
	FMemorySource Source;
	Source.Selection.Mounts.Add(TEXT("/Plugin/"), TEXT("X:/Plugins/Plugin/Content/"));
	Source.Selection.PackageRoots = {
		{ TEXT("/Game/Map"), { EOrigin::MapsToCook, TEXT("/Game/Map") } },
		{ TEXT("/Game/Map"), { EOrigin::AlwaysCook, TEXT("/Game") } },
		{ TEXT("/Game/Map"), { EOrigin::AlwaysCook, TEXT("/Game") } },
		{ TEXT("/Plugin/Menu"), { EOrigin::AdditionalDirectory, TEXT("/Plugin") } },
		{ TEXT("/Game/No/Omitted"), { EOrigin::AlwaysCook, TEXT("/Game") } },
		{ TEXT("/Game/No/Referenced"), { EOrigin::AlwaysCook, TEXT("/Game") } },
		{ TEXT("/Game/Editor/Tool"), { EOrigin::AlwaysCook, TEXT("/Game") } },
		{ TEXT("/Game/EditorStyle/Style"), { EOrigin::AlwaysCook, TEXT("/Game") } },
		{ TEXT("/Game/EditorWidgets/Widget"), { EOrigin::AlwaysCook, TEXT("/Game") } }
	};
	Source.Selection.Rules.NeverCookDirectories.Add(TEXT("/Game/No"));
	Source.Selection.Rules.bSkipEditorContent = true;
	FHotUpdatePackageFacts& Map = Source.Add(TEXT("/Game/Map"));
	Map.HardDependencies = { TEXT("/Engine/Body"), TEXT("/Script/Engine"), TEXT("/Game/External") };
	Map.SoftDependencies = { TEXT("/Game/No/Referenced"), TEXT("/Memory/Preview"), TEXT("/Engine/Body") };
	Source.Add(TEXT("/Plugin/Menu")).HardDependencies = { TEXT("/Engine/Body") };
	Source.Add(TEXT("/Game/No/Referenced"));
	Source.Add(TEXT("/Engine/Body")).HardDependencies = { TEXT("/Game/Map") };
	Source.Facts.FindOrAdd(TEXT("/Script/Engine")).Kind = EHotUpdateInputPackageKind::NonFile;
	Source.Facts.FindOrAdd(TEXT("/Memory/Preview")).Kind = EHotUpdateInputPackageKind::NonFile;
	Source.Add(TEXT("/Game/External")).Kind = EHotUpdateInputPackageKind::External;
	Source.Facts.FindChecked(TEXT("/Game/External")).SoftDependencies = { TEXT("/EnginePlugin/Shared") };
	Source.Add(TEXT("/EnginePlugin/Shared"));

	const FHotUpdateProjectInputs Result = FHotUpdateProjectInputCollector::Collect(Source);
	TestTrue(TEXT("Ready; one registry search"), Result.IsComplete() && Result.Status == EStatus::Ready
		&& Source.Starts == 1 && Source.Selections == 1 && Result.Diagnostics.IsEmpty());
	TestTrue(TEXT("Project + plugin roots, Engine + engine plugin + re-entered dependency"),
		Result.Packages.Num() == 5 && Result.Mounts.FindRef(TEXT("/Plugin/")) == TEXT("X:/Plugins/Plugin/Content/"));
	const auto Find = [&](const TCHAR* Name)
	{
		return Result.Packages.FindByPredicate([&](const FHotUpdateInputPackage& Package) { return Package.PackageName == Name; });
	};
	const auto* Root = Find(TEXT("/Game/Map"));
	const auto* Plugin = Find(TEXT("/Plugin/Menu"));
	const auto* Reentered = Find(TEXT("/Game/No/Referenced"));
	TestTrue(TEXT("All distinct reasons for direct roots"), Root && Root->IsRoot() && Root->RootReasons.Num() == 2
		&& Plugin && Plugin->IsRoot() && Plugin->RootReasons[0].Origin == EOrigin::AdditionalDirectory);
	TestTrue(TEXT("Default filters apply before, not after expansion"), Reentered && !Reentered->IsRoot()
		&& !Source.Queries.Contains(TEXT("/Game/No/Omitted")) && !Source.Queries.Contains(TEXT("/Game/Editor/Tool")));
	TestTrue(TEXT("Shared target, cycle, hard and soft preserved"), Root
		&& Root->HardDependencies.Contains(TEXT("/Engine/Body")) && Root->SoftDependencies.Contains(TEXT("/Engine/Body"))
		&& Find(TEXT("/Engine/Body")) && Find(TEXT("/EnginePlugin/Shared"))
		&& Source.Queries.FindRef(TEXT("/Engine/Body")) == 1 && Source.Queries.FindRef(TEXT("/Game/Map")) == 1);
	TestTrue(TEXT("2 NeverCook, 3 editor, 2 non-file, 1 external; traverse but do not package external"),
		Result.Exclusions.Num() == 8 && Result.TraversalOnly.Num() == 1
		&& Result.TraversalOnly[0].PackageName == TEXT("/Game/External")
		&& !Find(TEXT("/Script/Engine")) && !Find(TEXT("/Memory/Preview")) && !Find(TEXT("/Game/External")));

	Source.Selection.Rules.bIncludeDependencies = false;
	Source.Queries.Reset();
	const FHotUpdateProjectInputs Direct = FHotUpdateProjectInputCollector::Collect(Source);
	TestTrue(TEXT("Direct only still captures direct dependency facts"), Direct.IsComplete() && Direct.Packages.Num() == 2
		&& Source.Queries.Num() == 2 && Direct.Packages.ContainsByPredicate([](const FHotUpdateInputPackage& Package)
		{
			return Package.IsRoot() && Package.bDependenciesComplete && Package.SoftDependencies.Contains(TEXT("/Game/No/Referenced"));
		}));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateNeverCookBoundaryTest, "HotUpdate.Core.Snapshot.Input.Memory.NeverCookBoundary",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateNeverCookBoundaryTest::RunTest(const FString& Parameters)
{
	using namespace HotUpdateInputTests;
	FMemorySource Source;
	Source.Selection.PackageRoots = {
		{ TEXT("/Game/UI/Menu"), { EOrigin::AlwaysCook, TEXT("/Game") } },
		{ TEXT("/Game/UI2/Menu"), { EOrigin::AlwaysCook, TEXT("/Game") } }
	};
	Source.Add(TEXT("/Game/UI2/Menu"));
	for (const TCHAR* Directory : { TEXT("/Game/UI"), TEXT("/Game/UI/"), TEXT("\\Game\\UI") })
	{
		Source.Selection.Rules.NeverCookDirectories = { Directory };
		const auto Result = FHotUpdateProjectInputCollector::Collect(Source);
		TestTrue(Directory, Result.IsComplete() && Result.Exclusions.Num() == 1
			&& Result.Exclusions[0].PackageName == TEXT("/Game/UI/Menu") && Result.Packages.Num() == 1
			&& Result.Packages[0].PackageName == TEXT("/Game/UI2/Menu"));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateInputCaseConflictTest, "HotUpdate.Core.Snapshot.Input.Memory.CaseConflicts",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateInputCaseConflictTest::RunTest(const FString& Parameters)
{
	using namespace HotUpdateInputTests;
	FMemorySource Source;
	Source.Selection.Mounts.Add(TEXT("/Game/"), TEXT("X:/Content/"));
	const auto CheckConflict = [&](const TCHAR* Key)
	{
		const auto Inputs = FHotUpdateProjectInputCollector::Collect(Source);
		const auto Snapshot = FHotUpdateSourceSnapshotBuilder::Build({}, Inputs);
		TestTrue(Key, HasError(Inputs, TEXT("KeyConflict"), Key) && Source.Queries.IsEmpty()
			&& !Snapshot.IsComplete() && Snapshot.Entries.IsEmpty() && Snapshot.Diagnostics.Num() == 1
			&& Snapshot.Diagnostics[0].Code == TEXT("KeyConflict")
			&& Snapshot.Diagnostics[0].ResourceKey.Equals(Key, ESearchCase::CaseSensitive));
	};
	Source.Selection.PackageRoots = {
		{ TEXT("/Game/Test/Hero"), { EOrigin::AlwaysCook, TEXT("/Game/Test") } },
		{ TEXT("/Game/Test/hero"), { EOrigin::Explicit, {} } }
	};
	CheckConflict(TEXT("/Game/Test/hero"));
	Source.Selection.PackageRoots.Reset();
	Source.Selection.UFSFiles = {
		{ TEXT("X:/Content/Test/HUD.json"), { EOrigin::StageAsUFS, TEXT("/Game/Test") } },
		{ TEXT("X:/Content/Test/hud.json"), { EOrigin::Explicit, {} } }
	};
	CheckConflict(TEXT("/Game/Test/hud.json"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateInputEmptyTest, "HotUpdate.Core.Snapshot.Input.Memory.EmptyAndUFS",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateInputEmptyTest::RunTest(const FString& Parameters)
{
	using namespace HotUpdateInputTests;
	FMemorySource Source;
	Source.Selection.Rules.AlwaysCookDirectories.Add(TEXT("/Game/Empty"));
	Source.Selection.Rules.StageAsUFSDirectories.Add(TEXT("/Game/设定"));
	const FHotUpdateProjectInputs Empty = FHotUpdateProjectInputCollector::Collect(Source);
	TestTrue(TEXT("Completed empty selection"), Empty.Status == EStatus::Empty && Empty.IsComplete()
		&& Empty.Packages.IsEmpty() && Empty.UFSFiles.IsEmpty());
	const FString File = TEXT("X:/Content/设定/tuning.v2.json");
	Source.Selection.UFSFiles = {
		{ File, { EOrigin::StageAsUFS, TEXT("设定") } },
		{ File, { EOrigin::Explicit, {} } }
	};
	const FHotUpdateProjectInputs Files = FHotUpdateProjectInputCollector::Collect(Source);
	TestTrue(TEXT("Rules include empty directories and do not derive from the file list"),
		Empty.Rules == Source.Selection.Rules && Files.Rules == Empty.Rules);
	TestTrue(TEXT("Only UFS; no dependency queries"), Files.Status == EStatus::UFSOnly && Files.IsComplete()
		&& Files.Packages.IsEmpty() && Source.Queries.IsEmpty() && Files.UFSFiles.Num() == 1
		&& Files.UFSFiles[0].LocalSourcePath == File && Files.UFSFiles[0].RootReasons.Num() == 2);
	Source.bFailSelection = true;
	TestTrue(TEXT("Failed enumeration is not empty or UFS-only"),
		HasError(FHotUpdateProjectInputCollector::Collect(Source), TEXT("DirectoryReadFailed"), TEXT("Test")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateInputWaitTest, "HotUpdate.Core.Snapshot.Input.Memory.Registry",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateInputWaitTest::RunTest(const FString& Parameters)
{
	using namespace HotUpdateInputTests;
	FMemorySource Source;
	Source.Initial = ERegistry::Unavailable;
	const auto Unavailable = FHotUpdateProjectInputCollector::Collect(Source);
	TestTrue(TEXT("Unavailable, not empty"), !Unavailable.IsComplete() && Unavailable.Status == EStatus::RegistryUnavailable);
	Source.Initial = ERegistry::Gathering;
	Source.AfterTick = ERegistry::Gathering;
	FHotUpdateInputControl Control;
	Control.RegistryTimeoutSeconds = 0.005;
	const auto Timeout = FHotUpdateProjectInputCollector::Collect(Source, Control);
	TestTrue(TEXT("Gathering has a deadline"), !Timeout.IsComplete() && Timeout.Status == EStatus::RegistryTimedOut);
	Source.Initial = ERegistry::Ready;
	Source.bSlowStart = true;
	const auto Late = FHotUpdateProjectInputCollector::Collect(Source, Control);
	TestTrue(TEXT("A synchronous return after the deadline is not ready"), Late.Status == EStatus::RegistryTimedOut);
	Source.bSlowStart = false;
	Control.RegistryTimeoutSeconds = 5.0;
	Control.IsCancelled = [] { return true; };
	const int32 Starts = Source.Starts;
	TestTrue(TEXT("Cancelled before access"), FHotUpdateProjectInputCollector::Collect(Source, Control).Status == EStatus::Cancelled
		&& Source.Starts == Starts);
	Control.IsCancelled = [&] { return Source.Starts > Starts; };
	TestTrue(TEXT("Cancelled during initial search"), FHotUpdateProjectInputCollector::Collect(Source, Control).Status == EStatus::Cancelled);
	Source.Initial = ERegistry::Gathering;
	const int32 Ticks = Source.Ticks;
	Control.IsCancelled = [&] { return Source.Ticks > Ticks; };
	TestTrue(TEXT("Cancelled while gathering, no settings or package reads"),
		FHotUpdateProjectInputCollector::Collect(Source, Control).Status == EStatus::Cancelled
		&& Source.Selections == 0 && Source.Queries.IsEmpty());
	Source.AfterTick = ERegistry::Ready;
	TestTrue(TEXT("One tick to readiness; no repeated search"), FHotUpdateProjectInputCollector::Collect(Source).IsComplete()
		&& Source.Starts == Starts + 3 && Source.Selections == 1);
	Source.Final = ERegistry::Gathering;
	TestFalse(TEXT("Registry restarted during collection"), FHotUpdateProjectInputCollector::Collect(Source).IsComplete());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateInputPartialTest, "HotUpdate.Core.Snapshot.Input.Memory.PartialAndDirty",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateInputPartialTest::RunTest(const FString& Parameters)
{
	using namespace HotUpdateInputTests;
	FMemorySource Source;
	Source.Selection.PackageRoots.Add({ TEXT("/Game/Map"), { EOrigin::MapsToCook, TEXT("/Game/Map") } });
	Source.Add(TEXT("/Game/Map")).HardDependencies = { TEXT("/Game/Body") };
	const FString Body = TEXT("/Game/Body");
	TestTrue(TEXT("Missing dependency named"), HasError(FHotUpdateProjectInputCollector::Collect(Source), TEXT("MissingPackage"), Body));
	Source.Add(Body).bDependenciesComplete = false;
	TestTrue(TEXT("Failed dependency query is not a leaf"),
		HasError(FHotUpdateProjectInputCollector::Collect(Source), TEXT("DependencyQueryFailed"), Body));
	Source.Add(Body).bDirty = true;
	const auto Dirty = FHotUpdateProjectInputCollector::Collect(Source);
	TestTrue(TEXT("Dirty relevant package blocks without mutation"), HasError(Dirty, TEXT("DirtyPackage"), Body)
		&& !Dirty.Diagnostics[0].Remedy.IsEmpty() && Source.Facts.FindChecked(Body).bDirty);
	Source.Facts.FindChecked(Body).bDirty = false;
	Source.Add(TEXT("/Game/Unrelated")).bDirty = true;
	Source.Queries.Reset();
	FHotUpdateInputControl Control;
	Control.IsCancelled = [&] { return Source.Queries.Contains(Body); };
	const auto Interrupted = FHotUpdateProjectInputCollector::Collect(Source, Control);
	TestTrue(TEXT("Last package cancellation still wins"), Interrupted.Status == EStatus::Cancelled && !Interrupted.IsComplete());
	TestTrue(TEXT("Unrelated dirty package ignored"), FHotUpdateProjectInputCollector::Collect(Source).IsComplete()
		&& !Source.Queries.Contains(TEXT("/Game/Unrelated")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateInputThreadTest, "HotUpdate.Core.Snapshot.Input.Memory.ThreadBoundary",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateInputThreadTest::RunTest(const FString& Parameters)
{
	using namespace HotUpdateInputTests;
	FMemorySource Source;
	const auto Rejected = Async(EAsyncExecution::Thread, [&] { return FHotUpdateProjectInputCollector::Collect(Source); }).Get();
	TestTrue(TEXT("Worker touches no source"), Rejected.Status == EStatus::WrongThread && !Rejected.IsComplete()
		&& Source.Starts == 0 && Source.Selections == 0 && Source.Queries.IsEmpty());
	Source.Selection.PackageRoots.Add({ TEXT("/Game/Hero"), { EOrigin::Explicit, {} } });
	Source.Add(TEXT("/Game/Hero")).ClassPath = TEXT("/Script/Engine.Blueprint");
	const auto Frozen = FHotUpdateProjectInputCollector::Collect(Source);
	Source.Facts.Reset();
	TestTrue(TEXT("Worker reads independent values after the source is cleared"), Async(EAsyncExecution::Thread, [Frozen]
	{
		return Frozen.IsComplete() && Frozen.Packages.Num() == 1 && Frozen.Packages[0].ClassPath == TEXT("/Script/Engine.Blueprint")
			&& Frozen.Packages[0].LocalSourcePath == TEXT("X:/Content/Game/Hero.uasset");
	}).Get());
	return true;
}

#endif
