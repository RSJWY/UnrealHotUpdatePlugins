// Copyright czm. All Rights Reserved.

#include "Planning/PatchPlan.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Algo/Reverse.h"
#include "Core/HotUpdateTypes.h"
#include "Misc/AutomationTest.h"

namespace HotUpdatePatchAnalysisTests
{
	using EStatus = EHotUpdatePatchStatus;
	using EMode = EHotUpdateBuildContainerMode;
	using ECook = EHotUpdatePatchCookMode;
	using EProvider = EHotUpdateProviderKind;
	static const FString Map = TEXT("/Game/Test/Map");
	static const FString Hero = TEXT("/Game/Test/Hero");
	static const FString Body = TEXT("/Game/Test/Body");
	static const FString Icon = TEXT("/Game/Test/Icon");
	static const FString File = TEXT("/Game/Test/tuning.json");

	static FHotUpdateSourceSnapshot Snapshot(int32 Patch)
	{
		FHotUpdateSourceSnapshot S;
		S.Status = EHotUpdateInputStatus::Ready;
		S.Version = FString::Printf(TEXT("1.0.%d"), Patch);
		S.AssetFormat = EMode::IoStore;
		S.ScopeDigest = TEXT("original");
		const auto Add = [&](const FString& Key, const TCHAR* Hash, int64 Bytes) -> FHotUpdateSourceEntry&
		{
			auto& Entry = S.Entries.AddDefaulted_GetRef();
			Entry.Key = Key;
			Entry.SourceHash = Hash;
			Entry.SourceBytes = Bytes;
			Entry.bSelectionKnown = Entry.bDependenciesComplete = true;
			return Entry;
		};
		auto& World = Add(Map, TEXT("m1"), 10);
		World.ClassPath = TEXT("/Script/Engine.World");
		World.SelectionReasons.Add({ EHotUpdateInputOrigin::MapsToCook, Map });
		World.DirectDependencies.Add({ Hero });
		auto& Player = Add(Hero, Patch ? TEXT("h2") : TEXT("h1"), Patch ? 16 : 20);
		Player.DirectDependencies.Add({ Body });
		if (Patch)
		{
			Player.DirectDependencies.Add({ Icon, EHotUpdateSourceRelation::Soft });
			Add(Icon, TEXT("i1"), 6).SelectionReasons.Add({ EHotUpdateInputOrigin::AlwaysCook, TEXT("/Game/Test") });
		}
		Add(Body, TEXT("b1"), 12);
		auto& Tuning = Add(File, Patch == 2 ? TEXT("t2") : TEXT("t1"), 8);
		Tuning.Kind = EHotUpdateSourceKind::UFS;
		Tuning.SelectionReasons.Add({ EHotUpdateInputOrigin::StageAsUFS, TEXT("/Game/Test") });
		return S;
	}

	static FHotUpdatePatchInputs Sample(int32 Parent = 0, int32 Target = 1)
	{
		FHotUpdatePatchInputs In;
		auto& Base = In.Baseline;
		auto& Request = In.Request;
		In.Current = Snapshot(Target);
		Base.Source.Snapshot = Snapshot(Parent);
		Request.Kind = EHotUpdateBuildKind::Patch;
		Request.TargetVersion = In.Current.Version;
		Request.ParentVersion = Base.Source.Snapshot.Version;
		Request.CookMode = EHotUpdateCookMode::Incremental;
		Request.Container.Mode = EMode::IoStore;
		Base.bSuccess = Base.Source.bSuccess = true;
		Base.Source.Platform = TEXT("Windows");
		Base.Source.BaseVersion = TEXT("1.0.0");
		Base.Source.AssetFormat = TEXT("iostore");
		Base.Identity = { Request.TargetVersion, Request.ParentVersion, Base.Source.BaseVersion,
			Request.Platform, EMode::IoStore, Request.Container.Mode };
		auto Manifest = MakeShared<FHotUpdateManifest>();
		Manifest->VersionInfo = FHotUpdateVersionInfo::FromString(Request.ParentVersion);
		Manifest->VersionInfo.Platform = Base.Source.Platform;
		Manifest->BaseVersion = Base.Source.BaseVersion;
		Base.Source.Manifest = Manifest;
		In.Evidence.VerifiedProviders.Add(Body, { EProvider::Base, Manifest->BaseVersion, {} });
		if (Parent)
		{
			Manifest->PackageKind = EHotUpdatePackageKind::Patch;
			auto& Container = Manifest->Containers.AddDefaulted_GetRef();
			Container.ContainerName = TEXT("First");
			Container.ContainerType = EHotUpdateContainerType::Patch;
			Container.OriginVersion = Request.ParentVersion;
			const auto Fill = [](FHotUpdateFileInfo& Info, const TCHAR* Path)
			{
				Info.Path = Path;
				Info.Size = 10;
				Info.Hash = FString::ChrN(40, TEXT('a'));
			};
			Fill(Container.PakFile, TEXT("Paks/First.pak"));
			Fill(Container.UtocFile, TEXT("Paks/First.utoc"));
			Fill(Container.UcasFile, TEXT("Paks/First.ucas"));
			Fill(Container.AdditionalFiles.AddDefaulted_GetRef(), TEXT("Paks/First_s1.ucas"));
			Fill(Container.AdditionalFiles.AddDefaulted_GetRef(), TEXT("Paks/First.sig"));
			for (const auto& Key : { Hero, Icon })
			{
				In.Evidence.VerifiedProviders.Add(Key, { EProvider::Historical, Request.ParentVersion, Container.ContainerName });
			}
		}
		In.Graph = FHotUpdateDependencyGraph::Build(In.Current, EHotUpdateBuildDependency::IncludeAll);
		return In;
	}

	static FHotUpdatePatchPlan Analyze(const FHotUpdatePatchInputs& In)
	{
		return HotUpdatePlanning::AnalyzePatch(In.Request, In.Baseline, In.Current, In.Graph, In.Evidence);
	}

	static bool Has(const FHotUpdatePatchPlan& Plan, FName Code, const FString& Key = {})
	{
		return Plan.Diagnostics.ContainsByPredicate([&](const auto& D)
		{
			return D.Code == Code && (Key.IsEmpty() || D.ResourceKey == Key);
		});
	}

	static void RebuildGraph(FHotUpdatePatchInputs& In)
	{
		In.Graph = FHotUpdateDependencyGraph::Build(In.Current, EHotUpdateBuildDependency::IncludeAll);
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdatePatchAnalysisK2, "HotUpdate.Core.Plan.Analysis.K2",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdatePatchAnalysisK2::RunTest(const FString& Parameters)
{
	using namespace HotUpdatePatchAnalysisTests;
	const auto First = Analyze(Sample());
	const auto Chain = Analyze(Sample(1, 2));
	const auto Direct = Analyze(Sample(0, 2));
	TestTrue(TEXT("First: Body is available and cooked but never duplicated"),
		First.Status == EStatus::Ready && First.CookMode == ECook::Incremental
		&& First.PackagesToCook == TArray<FString>({ Body, Hero, Icon })
		&& First.PackagesToPack == TArray<FString>({ Hero, Icon }) && First.FilesToPack.IsEmpty()
		&& First.Providers.FindRef(Body).Kind == EProvider::Base && First.Providers.FindRef(Hero).Kind == EProvider::Current
		&& First.Providers.FindRef(Icon).Kind == EProvider::Current && First.SourceBytesToPack == 22);
	TestTrue(TEXT("Chained: only tuning, with first patch still supplying Hero"),
		Chain.Status == EStatus::Ready && Chain.CookMode == ECook::None && Chain.PackagesToCook.IsEmpty()
		&& Chain.RequiredCookOutputs.IsEmpty() && Chain.PackagesToPack.IsEmpty() && Chain.FilesToPack == TArray<FString>({ File })
		&& Chain.EffectiveMode == EMode::Pak && Chain.Identity.AssetFormat == EMode::IoStore
		&& Chain.Providers.FindRef(Hero).Kind == EProvider::Historical && Chain.Providers.FindRef(Hero).ContainerName == TEXT("First")
		&& Chain.InheritedContainers.Num() == 1 && Chain.InheritedContainers[0].OriginVersion == TEXT("1.0.1")
		&& Chain.InheritedContainers[0].AdditionalFiles.Num() == 2
		&& Chain.InheritedContainers[0].AdditionalFiles[0].Path == TEXT("Paks/First_s1.ucas")
		&& Chain.InheritedContainers[0].AdditionalFiles[1].Path == TEXT("Paks/First.sig"));
	TestTrue(TEXT("Direct: new UE and UFS sets, no first-patch inheritance"),
		Direct.Status == EStatus::Ready && Direct.CookMode == ECook::Incremental
		&& Direct.PackagesToCook == First.PackagesToCook && Direct.PackagesToPack == First.PackagesToPack
		&& Direct.FilesToPack == Chain.FilesToPack && Direct.InheritedContainers.IsEmpty()
		&& Direct.Providers.FindRef(Body).Kind == EProvider::Base && Direct.SourceBytesToPack == 30);
	auto Minimal = Sample(1, 2);
	auto Manifest = MakeShared<FHotUpdateManifest>(*Minimal.Baseline.Source.Manifest);
	FHotUpdateContainerInfo Moved;
	Moved.ContainerName = TEXT("ZChunk");
	Moved.ContainerType = EHotUpdateContainerType::Patch;
	Moved.OriginVersion = TEXT("1.0.0");
	Moved.PakFile = Manifest->Containers[0].PakFile;
	Moved.PakFile.Path = TEXT("Paks/ZChunk.pak");
	Manifest->Containers.Insert(Moved, 0);
	Minimal.Baseline.Source.Manifest = Manifest;
	Minimal.Evidence.VerifiedProviders.FindChecked(Body) = { EProvider::Historical, Moved.OriginVersion, Moved.ContainerName };
	const auto Inherited = Analyze(Minimal);
	TestTrue(TEXT("A stripped root container is historical; no alphabetical resort"),
		Inherited.Status == EStatus::Ready && Inherited.Providers.FindRef(Body).Kind == EProvider::Historical
		&& Inherited.InheritedContainers.Num() == 2 && Inherited.InheritedContainers[0].ContainerName == TEXT("ZChunk")
		&& Inherited.InheritedContainers[1].ContainerName == TEXT("First")
		&& Inherited.InheritedContainers[1].AdditionalFiles == Manifest->Containers[1].AdditionalFiles);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdatePatchAnalysisProofs, "HotUpdate.Core.Plan.Analysis.ProviderEvidence",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdatePatchAnalysisProofs::RunTest(const FString& Parameters)
{
	using namespace HotUpdatePatchAnalysisTests;
	auto In = Sample();
	In.Evidence.VerifiedProviders.Reset();
	In.Baseline.Source.LegacyChunkIds.Add(Body, 0);
	for (auto& Entry : In.Baseline.Source.Snapshot.Entries)
	{
		Entry.bDependenciesComplete = Entry.bSelectionKnown = false;
		Entry.DirectDependencies.Reset();
		Entry.SelectionReasons.Reset();
	}
	FHotUpdateDependencyEvidence Hints;
	Hints.ExternalProviders.Add(Body, TEXT("registered"));
	In.Graph = FHotUpdateDependencyGraph::Build(In.Current, EHotUpdateBuildDependency::None, Hints);
	const auto Unverified = Analyze(In);
	TestTrue(TEXT("Legacy hashes, chunk hint and graph membership are not availability"),
		Unverified.Status == EStatus::Blocked && Unverified.Providers.FindRef(Body).Kind == EProvider::Unknown
		&& Unverified.Diagnostics.ContainsByPredicate([](const auto& D)
		{
			return D.Code == TEXT("MissingProvider") && D.ResourceKey == Body
				&& D.Message.Contains(TEXT("/Game/Test/Map -> /Game/Test/Hero -> /Game/Test/Body"));
		}));
	In.Evidence.VerifiedProviders.Add(Body, { EProvider::Current, TEXT("1.0.1"), {} });
	TestTrue(TEXT("Caller cannot declare a target packed"), Analyze(In).Status == EStatus::Blocked);
	In.Evidence.VerifiedProviders.Reset();
	In.Evidence.VerifiedMissingCanPack.Add(Body);
	const auto Supplement = Analyze(In);
	TestTrue(TEXT("Verified missing hard dependency with actual source is packed once"),
		Supplement.Status == EStatus::Ready && Supplement.PackagesToPack == TArray<FString>({ Body, Hero, Icon })
		&& Supplement.PackReasons.FindRef(Body) == TEXT("MissingProvider")
		&& Supplement.SourceBytesToPack == 34 && Supplement.Diff.SourceBytesToPack == 22);
	In.Current.Exclusions.Add({ Body, EHotUpdateInputExclusion::NeverCook, TEXT("/Game/Test") });
	RebuildGraph(In);
	TestTrue(TEXT("Do not override exclusions"), Analyze(In).Status == EStatus::Blocked);

	In = Sample(1, 2);
	In.Evidence.VerifiedProviders.FindChecked(Hero).OriginVersion = TEXT("1.0.0");
	TestTrue(TEXT("Container name alone is not history proof"), Has(Analyze(In), TEXT("MissingProvider"), Hero));
	In = Sample();
	In.Current = Snapshot(0);
	In.Current.Version = In.Request.TargetVersion;
	In.Evidence.VerifiedProviders.Reset();
	In.Evidence.VerifiedProviders.Add(Hero, { EProvider::Base, TEXT("1.0.0"), {} });
	RebuildGraph(In);
	const auto Same = Analyze(In);
	TestTrue(TEXT("No source changes does not mask missing hard provider"),
		Same.Status == EStatus::Blocked && Has(Same, TEXT("MissingProvider"), Body) && !Has(Same, TEXT("NoChanges"))
		&& !Same.Diff.Diagnostics.ContainsByPredicate([](const auto& D) { return D.Code == TEXT("NoChanges"); }));
	In.Evidence.VerifiedProviders.Add(Body, { EProvider::Base, TEXT("1.0.0"), {} });
	const auto NoOp = Analyze(In);
	TestTrue(TEXT("All dependencies proved and no change: no implicit Full or compile"),
		NoOp.Status == EStatus::NoChanges && !NoOp.bCompile && NoOp.CookMode == ECook::None
		&& NoOp.PackagesToCook.IsEmpty() && NoOp.RequiredCookOutputs.IsEmpty());
	In.Current.Entries.Pop();
	In.Evidence.Missing.Add(File, { EHotUpdateMissingFact::Unknown, TEXT("locked: D:/private/tuning.json") });
	RebuildGraph(In);
	const auto Locked = Analyze(In);
	TestTrue(TEXT("Per-key read evidence stays blocked without forwarding the local path"),
		Locked.Status == EStatus::Blocked && Has(Locked, TEXT("IncompleteScan"), File)
		&& Locked.Diff.Unknown.Num() == 1 && !Locked.Diff.Unknown[0].Detail.Contains(TEXT("private"))
		&& !Locked.Diagnostics.ContainsByPredicate([](const auto& D) { return D.Message.Contains(TEXT("private")); }));
	auto Renamed = In.Baseline.Source.Snapshot.Entries.Last();
	Renamed.Key = TEXT("/Game/Test/renamed.json");
	In.Current.Entries.Add(Renamed);
	In.Current.Diagnostics.Add({ TEXT("Probe"), EHotUpdateDiagnosticSeverity::Warning, TEXT("SourceSnapshot"), File,
		TEXT("locked /home/private/tuning.json"), TEXT("retry") });
	In.Evidence.Missing.Add(File, { EHotUpdateMissingFact::ConfirmedDeleted, TEXT("original name no longer exists") });
	RebuildGraph(In);
	const auto Move = Analyze(In);
	TestTrue(TEXT("Keep the virtual rename candidate, not paths embedded in external diagnostics"),
		Move.Status == EStatus::Blocked && Has(Move, TEXT("DeletionUnsupported"), File)
		&& Move.Diagnostics.ContainsByPredicate([&](const auto& D)
			{ return D.Code == TEXT("PossibleRename") && D.ResourceKey == File && D.Message.Contains(Renamed.Key); })
		&& !Move.Diagnostics.ContainsByPredicate([](const auto& D) { return D.Message.Contains(TEXT("private")); }));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdatePatchAnalysisTerminals, "HotUpdate.Core.Plan.Analysis.ExternalTerminals",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdatePatchAnalysisTerminals::RunTest(const FString& Parameters)
{
	using namespace HotUpdatePatchAnalysisTests;
	auto In = Sample();
	const FString Script = TEXT("/Script/NavigationSystem");
	const FString Engine = TEXT("/Engine/Materials/Default");
	const FString Optional = TEXT("/Game/Test/Optional");
	auto& Edges = In.Current.Entries[1].DirectDependencies;
	Edges.Add({ Script });
	Edges.Add({ Engine });
	Edges.Add({ Optional, EHotUpdateSourceRelation::Soft });
	RebuildGraph(In);
	const auto Unknown = Analyze(In);
	TestTrue(TEXT("Neither script nor engine directory constitutes evidence"),
		Unknown.Status == EStatus::Blocked && Has(Unknown, TEXT("MissingProvider"), Script)
		&& Has(Unknown, TEXT("MissingProvider"), Engine));
	for (const auto& Key : { Script, Engine }) In.Evidence.VerifiedProviders.Add(Key, { EProvider::Engine, {}, {} });
	const auto Verified = Analyze(In);
	TestTrue(TEXT("Verified terminals available, soft unknown recorded, no external Cook or pack"),
		Verified.Status == EStatus::Ready && Verified.Providers.FindRef(Script).Kind == EProvider::Engine
		&& Verified.Providers.FindRef(Engine).Kind == EProvider::Engine && Verified.Providers.Contains(Optional)
		&& Verified.Providers.FindRef(Optional).Kind == EProvider::Unknown
		&& Verified.PackagesToPack == TArray<FString>({ Hero, Icon })
		&& Verified.PackagesToCook == TArray<FString>({ Body, Hero, Icon }));
	auto& Traversal = In.Current.TraversalOnly.AddDefaulted_GetRef();
	Traversal.Key = Engine;
	RebuildGraph(In);
	const auto Incomplete = Analyze(In);
	TestTrue(TEXT("Traversal-only missing dependencies cannot be hidden by engine proof"),
		Incomplete.Status == EStatus::Blocked && Has(Incomplete, TEXT("IncompleteScan"), Engine));
	Traversal.bDependenciesComplete = true;
	Traversal.DirectDependencies.Add({ TEXT("/Script/InterchangeEngine") });
	RebuildGraph(In);
	TestTrue(TEXT("Traversal-only hard edge requires its own proof"),
		Has(Analyze(In), TEXT("MissingProvider"), TEXT("/Script/InterchangeEngine")));
	In.Evidence.VerifiedProviders.Add(TEXT("/Script/InterchangeEngine"), { EProvider::Engine, {}, {} });
	RebuildGraph(In);
	TestTrue(TEXT("Complete traversal with verified terminals"), Analyze(In).Status == EStatus::Ready);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdatePatchAnalysisModes, "HotUpdate.Core.Plan.Analysis.ModesAndOutputs",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdatePatchAnalysisModes::RunTest(const FString& Parameters)
{
	using namespace HotUpdatePatchAnalysisTests;
	auto In = Sample();
	In.Evidence.RequiredSidecars.Add(Hero, { TEXT(".uexp"), TEXT(".ubulk") });
	In.Current.Entries[0].SourceHash = TEXT("m2");
	RebuildGraph(In);
	In.Request.CookMode = EHotUpdateCookMode::Full;
	const auto Full = Analyze(In);
	TestTrue(TEXT("Explicit Full mode and complete required outputs"), Full.Status == EStatus::Ready
		&& Full.CookMode == ECook::Full && Full.bCompile && Full.PackagesToCook.IsEmpty()
		&& Full.RequiredCookOutputs == TArray<FString>({ Body + TEXT(".uasset"), Hero + TEXT(".uasset"),
			Hero + TEXT(".ubulk"), Hero + TEXT(".uexp"), Icon + TEXT(".uasset"), Map + TEXT(".umap"),
			TEXT("packagestore.manifest"), TEXT("scriptobjects.bin") }));
	In.Request.CookMode = EHotUpdateCookMode::Skip;
	const auto Skip = Analyze(In);
	TestTrue(TEXT("Skip plans no Cook invocation and retains cache requirements"), Skip.Status == EStatus::Ready
		&& Skip.CookMode == ECook::Skip && !Skip.bCompile && Skip.PackagesToCook.IsEmpty()
		&& Skip.RequiredCookOutputs == Full.RequiredCookOutputs && Skip.CookInputDigest == Full.CookInputDigest
		&& Skip.PlanDigest != Full.PlanDigest && !Skip.CookInputDigest.IsEmpty());
	In.Evidence.RequiredSidecars.FindChecked(Hero).Add(TEXT("../../secret"));
	TestTrue(TEXT("Cannot inject a local file through sidecar declarations"), Has(Analyze(In), TEXT("InvalidCookOutput"), Hero));

	In = Sample();
	In.Baseline.Source.AssetFormat.Reset();
	In.Baseline.Source.Snapshot.AssetFormat = In.Baseline.Identity.AssetFormat = EMode::ProjectDefault;
	const auto Legacy = Analyze(In);
	TestTrue(TEXT("No defaulting old UE format to requested mode"), Legacy.Status == EStatus::Blocked
		&& Has(Legacy, TEXT("UnknownAssetFormat")));
	In.Evidence.VerifiedAssetFormat = EMode::IoStore;
	const auto Resolved = Analyze(In);
	TestTrue(TEXT("Independently verified old format"), Resolved.Status == EStatus::Ready && Resolved.Identity.AssetFormat == EMode::IoStore);
	In.Evidence.VerifiedAssetFormat = EMode::Pak;
	TestTrue(TEXT("Verified mismatch is still blocking"), Has(Analyze(In), TEXT("AssetFormatMismatch")));
	In = Sample(1, 2);
	In.Request.CookMode = EHotUpdateCookMode::Full;
	In.Request.Container.Mode = In.Baseline.Identity.RequestedMode = In.Current.AssetFormat = EMode::Pak;
	const auto OnlyFile = Analyze(In);
	TestTrue(TEXT("Pure UFS overrides Full and retains UE format"), OnlyFile.Status == EStatus::Ready
		&& OnlyFile.Identity.AssetFormat == EMode::IoStore && OnlyFile.EffectiveMode == EMode::Pak
		&& OnlyFile.CookMode == ECook::None && !OnlyFile.bCompile && OnlyFile.RequiredCookOutputs.IsEmpty());
	In.Request.Kind = EHotUpdateBuildKind::Custom;
	TestTrue(TEXT("Custom cannot borrow a patch identity"), Has(Analyze(In), TEXT("InvalidPatchInputs")));
	In = Sample();
	In.Request.BaselineFile = TEXT("D:/selected/filemanifest.json");
	In.Baseline.FileManifestPath = TEXT("D:/previous/filemanifest.json");
	TestTrue(TEXT("A new explicit selection cannot use a previous resolution of the same version"),
		Has(Analyze(In), TEXT("InvalidPatchInputs")));
	In = Sample();
	In.Current.AssetFormat = EMode::Pak;
	TestTrue(TEXT("The source snapshot and effective request must agree for UE assets"),
		Has(Analyze(In), TEXT("ConflictingAssetFormat")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdatePatchAnalysisDigests, "HotUpdate.Core.Plan.Analysis.PortableDigests",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdatePatchAnalysisDigests::RunTest(const FString& Parameters)
{
	using namespace HotUpdatePatchAnalysisTests;
	auto In = Sample(1, 2);
	In.Evidence.EngineVersion = TEXT("5.9.0");
	In.Evidence.BuildOptionsDigest = TEXT("options-a");
	In.Request.OutputRoot = TEXT("D:/Old/Output");
	In.Baseline.Source.FileManifestHash = TEXT("original bytes");
	const auto Original = Analyze(In);
	TestTrue(TEXT("Non-empty semantic digests"), Original.Status == EStatus::Ready
		&& !Original.InputDigest.IsEmpty() && !Original.PlanDigest.IsEmpty());
	const auto Change = [&](const TCHAR* Label, auto Edit)
	{
		auto Changed = In;
		Edit(Changed);
		RebuildGraph(Changed);
		const auto Plan = Analyze(Changed);
		TestTrue(Label, Plan.Status == EStatus::Ready && Plan.InputDigest != Original.InputDigest
			&& Plan.PlanDigest != Original.PlanDigest);
	};
	Change(TEXT("Engine version"), [](auto& I) { I.Evidence.EngineVersion = TEXT("5.9.1"); });
	Change(TEXT("Effective build options"), [](auto& I) { I.Evidence.BuildOptionsDigest = TEXT("options-b"); });
	Change(TEXT("Container recipe"), [](auto& I) { ++I.Request.Container.CompressionLevel; });
	Change(TEXT("Scope"), [](auto& I) { I.Current.ScopeDigest = TEXT("other"); });
	Change(TEXT("Current source"), [](auto& I) { I.Current.Entries.Last().SourceHash = TEXT("t3"); });
	Change(TEXT("Semantic baseline source"), [](auto& I) { ++I.Baseline.Source.Snapshot.Entries[1].SourceBytes; });
	Change(TEXT("Typed dependency edge"), [](auto& I)
	{
		I.Current.Entries[1].DirectDependencies.Last().Relation = EHotUpdateSourceRelation::Hard;
	});
	Change(TEXT("Placement"), [](auto& I) { I.Current.Entries[1].Placement.PlannedChunk = 7; });
	Change(TEXT("Provider decision"), [](auto& I)
	{
		I.Evidence.VerifiedProviders.FindChecked(Body) = { EProvider::Historical, TEXT("1.0.1"), TEXT("First") };
	});
	Change(TEXT("Inherited partition hash"), [](auto& I)
	{
		auto Manifest = MakeShared<FHotUpdateManifest>(*I.Baseline.Source.Manifest);
		Manifest->Containers[0].AdditionalFiles[0].Hash = FString::ChrN(40, TEXT('b'));
		I.Baseline.Source.Manifest = Manifest;
	});
	Change(TEXT("Companion order is significant"), [](auto& I)
	{
		auto Manifest = MakeShared<FHotUpdateManifest>(*I.Baseline.Source.Manifest);
		Algo::Reverse(Manifest->Containers[0].AdditionalFiles);
		I.Baseline.Source.Manifest = Manifest;
	});

	In.Request.OutputRoot = TEXT("E:/Other/Output");
	In.Request.BaselineFile = In.Baseline.FileManifestPath = TEXT("E:/Other/filemanifest.json");
	In.Baseline.Source.FileManifestHash = TEXT("new timestamp and reversed files");
	auto Manifest = MakeShared<FHotUpdateManifest>(*In.Baseline.Source.Manifest);
	Manifest->VersionInfo.Timestamp += 42;
	In.Baseline.Source.Manifest = Manifest;
	for (auto* SnapshotValue : { &In.Current, &In.Baseline.Source.Snapshot })
	{
		for (auto& Entry : SnapshotValue->Entries)
		{
			Entry.LocalSourcePath = TEXT("E:/Other/") + Entry.Key;
			Algo::Reverse(Entry.DirectDependencies);
		}
		Algo::Reverse(SnapshotValue->Entries);
	}
	auto Proof = In.Evidence.VerifiedProviders.FindChecked(Body);
	In.Evidence.VerifiedProviders.Remove(Body);
	In.Evidence.VerifiedProviders.Add(Body, Proof);
	RebuildGraph(In);
	const auto Reordered = Analyze(In);
	TestTrue(TEXT("Disk roots, manifest byte hash, timestamp, files, edges and evidence order do not matter"),
		Reordered.Status == EStatus::Ready && Reordered.InputDigest == Original.InputDigest
		&& Reordered.PlanDigest == Original.PlanDigest);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdatePatchAnalysisRecheck, "HotUpdate.Core.Plan.Analysis.RescanAndTamper",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdatePatchAnalysisRecheck::RunTest(const FString& Parameters)
{
	using namespace HotUpdatePatchAnalysisTests;
	using HotUpdatePlanning::RevalidatePatch;
	auto Inputs = Sample();
	const auto Preview = Analyze(Inputs);
	int32 Collections = 0;
	int32 Inspections = 0;
	const auto Scan = [&](FHotUpdatePatchInputs& Out)
	{
		++Collections;
		Out = Inputs;
		RebuildGraph(Out);
		return true;
	};
	const auto Inspect = [&](const FHotUpdatePatchInputs&, const FHotUpdatePatchPlan&)
	{
		++Inspections;
		FHotUpdatePatchChecks Checks;
		Checks.bOutputVerified = true;
		return Checks;
	};
	TestTrue(TEXT("Matching preview recollected then inspected"),
		RevalidatePatch(Preview, Scan, Inspect).Status == EStatus::Ready && Collections == 1 && Inspections == 1);
	auto NewFile = Inputs.Current.Entries.Last();
	NewFile.Key = TEXT("/Game/Test/new.json");
	Inputs.Current.Entries.Add(NewFile);
	const auto New = RevalidatePatch(Preview, Scan, Inspect);
	TestTrue(TEXT("Full recollection detects a key that was not listed"), New.Status == EStatus::PlanStale
		&& Has(New, TEXT("PlanStale"), NewFile.Key));
	Inputs.Current.Entries.Pop();
	Inputs.Current.Entries[1].SourceHash = TEXT("late edit");
	const auto Late = RevalidatePatch(Preview, Scan, Inspect, EHotUpdatePatchCheckpoint::BeforeCommit);
	TestTrue(TEXT("Mutation during execution rejects commit"), Late.Status == EStatus::PlanStale && Has(Late, TEXT("PlanStale"), Hero));
	Inputs = Sample();
	Inputs.Current.ScopeDigest = TEXT("narrower");
	TestTrue(TEXT("Rescan attributes scope change"), Has(RevalidatePatch(Preview, Scan, Inspect), TEXT("PlanStale"), TEXT("Scope")));
	Inputs = Sample();
	Inputs.Baseline.Source.Snapshot.Entries[1].SourceHash = TEXT("different baseline");
	TestTrue(TEXT("Rescan attributes baseline change"), Has(RevalidatePatch(Preview, Scan, Inspect), TEXT("PlanStale"), TEXT("Baseline")));
	Inputs = Sample();
	auto Altered = Preview;
	Altered.FilesToPack.Add(TEXT("D:/private/foreign.json"));
	const auto Invalid = RevalidatePatch(Altered, Scan, Inspect);
	TestTrue(TEXT("Original stored digest cannot authorize edited path list"), Invalid.Status == EStatus::PlanStale
		&& Has(Invalid, TEXT("PlanStale"), TEXT("Preview")) && Invalid.FilesToPack.IsEmpty());
	Altered = Preview;
	Altered.RequiredCookOutputs.Pop();
	TestTrue(TEXT("Cannot drop required metadata"), RevalidatePatch(Altered, Scan, Inspect).Status == EStatus::PlanStale);
	Altered = Preview;
	if (!TestEqual(TEXT("Tamper fixture has one edit"), Altered.Diff.Modified.Num(), 1)) return false;
	Altered.Diff.Modified[0].NewHash = TEXT("other");
	TestTrue(TEXT("Cannot rewrite diff"), RevalidatePatch(Altered, Scan, Inspect).Status == EStatus::PlanStale);
	Inputs = Sample(1, 2);
	Altered = Analyze(Inputs);
	if (!TestEqual(TEXT("Tamper fixture inherits a container"), Altered.InheritedContainers.Num(), 1)
		|| !TestEqual(TEXT("Tamper fixture has both companions"), Altered.InheritedContainers[0].AdditionalFiles.Num(), 2)) return false;
	Altered.InheritedContainers[0].AdditionalFiles.Pop();
	TestTrue(TEXT("Cannot drop a historical file"), RevalidatePatch(Altered, Scan, Inspect).Status == EStatus::PlanStale);
	const auto Failed = RevalidatePatch(Preview, [](FHotUpdatePatchInputs&) { return false; }, Inspect);
	TestTrue(TEXT("Cannot reuse preview on failed collection or reach output inspection for stale inputs"),
		Failed.Status == EStatus::PlanStale && Inspections == 1 && Collections == 9);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdatePatchAnalysisCache, "HotUpdate.Core.Plan.Analysis.CacheAndOutput",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdatePatchAnalysisCache::RunTest(const FString& Parameters)
{
	using namespace HotUpdatePatchAnalysisTests;
	using HotUpdatePlanning::RevalidatePatch;
	auto Inputs = Sample();
	Inputs.Evidence.RequiredSidecars.Add(Hero, { TEXT(".ubulk") });
	const auto Built = Analyze(Inputs);
	FHotUpdatePatchChecks Local;
	Local.bOutputVerified = true;
	Local.CookInputDigest = Built.CookInputDigest;
	Local.VerifiedCookOutputs = { Body + TEXT(".uasset"), Hero + TEXT(".uasset"), Hero + TEXT(".ubulk"),
		Icon + TEXT(".uasset"), TEXT("packagestore.manifest"), TEXT("scriptobjects.bin") };
	const auto Scan = [&](FHotUpdatePatchInputs& Out) { Out = Inputs; return true; };
	const auto Inspect = [&](const FHotUpdatePatchInputs&, const FHotUpdatePatchPlan&) { return Local; };
	TestTrue(TEXT("All verified outputs at commit"), RevalidatePatch(Built, Scan, Inspect,
		EHotUpdatePatchCheckpoint::BeforeCommit).Status == EStatus::Ready);
	Local.VerifiedCookOutputs.Add(TEXT("/Game/Test/Unexpected.uasset"));
	TestTrue(TEXT("Unexpected package at commit blocks"), Has(RevalidatePatch(Built, Scan, Inspect,
		EHotUpdatePatchCheckpoint::BeforeCommit), TEXT("UnexpectedCookOutput")));
	Local.VerifiedCookOutputs.Remove(TEXT("/Game/Test/Unexpected.uasset"));
	Inputs.Request.CookMode = EHotUpdateCookMode::Skip;
	const auto Skip = Analyze(Inputs);
	TestTrue(TEXT("Skip accepts corresponding cook provenance and outputs"),
		RevalidatePatch(Skip, Scan, Inspect).Status == EStatus::Ready);
	Local.bOutputVerified = false;
	const auto Output = RevalidatePatch(Skip, Scan, Inspect);
	TestTrue(TEXT("Output check independent of portable input digest"), Output.Status == EStatus::Blocked
		&& Output.InputDigest == Skip.InputDigest && Has(Output, TEXT("OutputNotVerified")));
	Local.bOutputVerified = true;
	Local.CookInputDigest = TEXT("obsolete");
	TestTrue(TEXT("Existing files alone are not cache proof"), Has(RevalidatePatch(Skip, Scan, Inspect), TEXT("CookInputMismatch")));
	Local.CookInputDigest = Built.CookInputDigest;
	for (const auto& OutputKey : Built.RequiredCookOutputs)
	{
		Local.VerifiedCookOutputs.Remove(OutputKey);
		const auto Missing = RevalidatePatch(Skip, Scan, Inspect);
		TestTrue(TEXT("Skip requires every package, metadata and companion"), Missing.Status == EStatus::Blocked
			&& Has(Missing, TEXT("MissingCookOutput"), OutputKey));
		Local.VerifiedCookOutputs.Add(OutputKey);
	}
	return true;
}

#endif
