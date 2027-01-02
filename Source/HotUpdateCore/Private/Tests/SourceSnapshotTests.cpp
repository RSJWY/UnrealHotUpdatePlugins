// Copyright czm. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS

#include "Snapshot/SourceFileReader.h"
#include "Algo/Reverse.h"
#include "Async/Async.h"
#include "CoreGlobals.h"
#include "HAL/CriticalSection.h"
#include "HAL/Event.h"
#include "HAL/FileManager.h"
#include "Kismet/BlueprintFunctionLibrary.h"
#include "Core/HotUpdateFileUtils.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "Misc/Guid.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "Misc/ScopeLock.h"

namespace HotUpdateSnapshotTests
{
	using EOrigin = EHotUpdateInputOrigin;
	using EStatus = EHotUpdateInputStatus;
	using EKind = EHotUpdateSourceKind;
	using ERelation = EHotUpdateSourceRelation;

	struct FMemoryFiles : HotUpdateSnapshot::FSourceFileReader
	{
		virtual FFileStatData Stat(const FString& Path) override
		{
			return FFileStatData({}, {}, {}, 17, false, false);
		}

		virtual FString Hash(const FString& Path, const FHotUpdateSnapshotControl& Control) override
		{
			return TEXT("0123456789abcdef0123456789abcdef01234567");
		}
	};

	static FHotUpdateInputPackage Package(const FString& Key, const FString& File)
	{
		FHotUpdateInputPackage Result;
		Result.PackageName = Key;
		Result.LocalSourcePath = File;
		Result.bDependenciesComplete = true;
		return Result;
	}

	static FHotUpdateProjectInputs FilesOnly(int32 Count)
	{
		FHotUpdateProjectInputs Inputs;
		Inputs.Status = Count ? EStatus::UFSOnly : EStatus::Empty;
		Inputs.Mounts.Add(TEXT("/Game/"), TEXT("X:/Content"));
		for (int32 Index = 0; Index < Count; ++Index)
		{
			Inputs.UFSFiles.Add({ FString::Printf(TEXT("X:/Content/%d.txt"), Index), { { EOrigin::Explicit, {} } } });
		}
		return Inputs;
	}

	static FHotUpdateProjectInputs Sample(const FString& Root)
	{
		FHotUpdateProjectInputs Inputs;
		Inputs.Status = EStatus::Ready;
		Inputs.Mounts.Add(TEXT("/Game/"), Root / TEXT("Content/"));
		Inputs.Mounts.Add(TEXT("/Engine/"), Root / TEXT("Engine/Content"));
		Inputs.Mounts.Add(TEXT("/Controls/"), Root / TEXT("Engine/Plugins/Controls/Content"));
		Inputs.Mounts.Add(TEXT("/Demo/"), Root / TEXT("Plugins/Demo/Content"));
		Inputs.Rules.MapsToCook = { TEXT("/Game/关卡/Map") };
		Inputs.Rules.AlwaysCookDirectories = { TEXT("/Game/关卡"), TEXT("/Game/Empty") };
		Inputs.Rules.StageAsUFSDirectories = { TEXT("/Game/配置") };
		auto Map = Package(TEXT("/Game/关卡/Map"), Root / TEXT("Content\\关卡\\Map.umap"));
		Map.ClassPath = TEXT("/Script/Engine.World");
		Map.RootReasons = { { EOrigin::MapsToCook, Map.PackageName } };
		Map.HardDependencies = { TEXT("/Script/Engine"), TEXT("/Game/External"), TEXT("/Demo/Menu"), TEXT("/Demo/Menu") };
		Map.SoftDependencies = { TEXT("/Engine/Body"), TEXT("/Demo/Menu") };
		Inputs.Packages.Add(Map);
		Map.RootReasons = { { EOrigin::AlwaysCook, TEXT("/Game/关卡") }, { EOrigin::MapsToCook, Map.PackageName } };
		Inputs.Packages.Add(Map);
		Inputs.Packages.Add(Package(TEXT("/Demo/Menu"), Root / TEXT("Plugins/Demo/Content/Menu.uasset")));
		Inputs.Packages.Add(Package(TEXT("/Engine/Body"), Root / TEXT("Engine/Content/Body.uasset")));
		Inputs.Packages.Add(Package(TEXT("/Controls/Gizmo"), Root / TEXT("Engine/Plugins/Controls/Content/Gizmo.uasset")));
		auto External = Package(TEXT("/Game/External"), Root / TEXT("Content/External.uasset"));
		External.Kind = EHotUpdateInputPackageKind::External;
		External.SoftDependencies.Add(TEXT("/Controls/Gizmo"));
		Inputs.TraversalOnly.Add(External);
		Inputs.Exclusions = {
			{ TEXT("/Script/Engine"), EHotUpdateInputExclusion::NonFile, {} },
			{ External.PackageName, EHotUpdateInputExclusion::External, {} }
		};
		Inputs.UFSFiles = {
			{ Root / TEXT("Content/配置/tuning.cn.v2.json"), { { EOrigin::StageAsUFS, TEXT("/Game/配置") } } },
			{ Root / TEXT("Content\\配置\\tuning.cn.v2.json"), { { EOrigin::Explicit, {} } } }
		};
		return Inputs;
	}

	static const FHotUpdateSourceEntry* Find(const FHotUpdateSourceSnapshot& Snapshot, const TCHAR* Key)
	{
		return Snapshot.Entries.FindByPredicate([&](const FHotUpdateSourceEntry& Entry)
		{
			return Entry.Key.Equals(Key, ESearchCase::CaseSensitive);
		});
	}

	static bool Failed(const FHotUpdateSourceSnapshot& Snapshot, FName Code, const FString& Key)
	{
		return !Snapshot.IsComplete() && Snapshot.Entries.IsEmpty() && Snapshot.MakeStableSequence().IsEmpty()
			&& Snapshot.Diagnostics.ContainsByPredicate([&](const FHotUpdateDiagnostic& Error)
			{
				return Error.Severity == EHotUpdateDiagnosticSeverity::Error && Error.Code == Code && Error.ResourceKey == Key;
			});
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdatePortableKeysTest, "HotUpdate.Core.Snapshot.PortableKeys",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdatePortableKeysTest::RunTest(const FString& Parameters)
{
	using namespace HotUpdateSnapshotTests;
	FMemoryFiles Files;
	FHotUpdateBuildRequest Request;
	Request.TargetVersion = TEXT("1.0.2");
	Request.Platform = EHotUpdateBuildPlatform::Android;
	Request.TextureFormat = EHotUpdateBuildTextureFormat::ASTC;
	Request.Container.Mode = EHotUpdateBuildContainerMode::IoStore;
	const auto Build = [&](const FHotUpdateProjectInputs& Inputs) { return HotUpdateSnapshot::Build(Request, Inputs, Files); };
	const auto First = Build(Sample(TEXT("D:/A")));
	auto Other = Sample(TEXT("X:/Other Project"));
	Algo::Reverse(Other.Packages);
	Algo::Reverse(Other.Exclusions);
	Algo::Reverse(Other.UFSFiles);
	Algo::Reverse(Other.Rules.AlwaysCookDirectories);
	Other.Rules.AlwaysCookDirectories.Add(TEXT("\\Game\\Empty\\"));
	for (auto& Item : Other.Packages)
	{
		Algo::Reverse(Item.RootReasons);
		Algo::Reverse(Item.HardDependencies);
		Algo::Reverse(Item.SoftDependencies);
	}
	Request.OutputRoot = TEXT("X:/Scratch");
	const auto Second = Build(Other);
	const auto Sequence = First.MakeStableSequence();
	TestTrue(TEXT("Portable, nonempty sequence and rule digest"), First.IsComplete() && Second.IsComplete()
		&& !Sequence.IsEmpty() && Sequence == Second.MakeStableSequence() && !First.ScopeDigest.IsEmpty()
		&& First.ScopeDigest == Second.ScopeDigest && First.Entries.Num() == 5 && Second.Entries.Num() == 5
		&& First.Entries[0].LocalSourcePath != Second.Entries[0].LocalSourcePath);
	TestTrue(TEXT("Frozen identity"), First.Version == Request.TargetVersion && First.Platform == Request.Platform
		&& First.TextureFormat == Request.TextureFormat && First.AssetFormat == Request.Container.Mode);
	for (int32 Index = 1; Index < First.Entries.Num(); ++Index)
	{
		TestTrue(TEXT("Sorted unique keys"), First.Entries[Index - 1].Key.Compare(First.Entries[Index].Key, ESearchCase::CaseSensitive) < 0);
	}
	Other.TraversalOnly[0].SoftDependencies.Reset();
	const auto LessEdges = Build(Other);
	TestTrue(TEXT("A traversal-only edge contributes to the sequence, not scope"), LessEdges.IsComplete()
		&& LessEdges.ScopeDigest == First.ScopeDigest && LessEdges.MakeStableSequence() != Sequence);
	Other.UFSFiles.Reset();
	const auto LessFiles = Build(Other);
	TestTrue(TEXT("Enumerated files do not define the rules"), LessFiles.IsComplete() && LessFiles.ScopeDigest == First.ScopeDigest
		&& LessFiles.MakeStableSequence() != LessEdges.MakeStableSequence());
	Other.Rules.AdditionalDirectories.Add(TEXT("/Game/Startup"));
	const auto MoreRules = Build(Other);
	TestTrue(TEXT("An empty additional directory still changes scope"), MoreRules.IsComplete()
		&& MoreRules.Entries.Num() == LessFiles.Entries.Num() && MoreRules.ScopeDigest != LessFiles.ScopeDigest);
	Other.Rules.AdditionalDirectories.Reset();
	Other.Rules.bIncludeDependencies = false;
	TestTrue(TEXT("Dependency option participates in scope"), Build(Other).ScopeDigest != LessFiles.ScopeDigest);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateFilesAndPackagesTest, "HotUpdate.Core.Snapshot.FilesAndPackages",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateFilesAndPackagesTest::RunTest(const FString& Parameters)
{
	using namespace HotUpdateSnapshotTests;
	FMemoryFiles Files;
	const auto Result = HotUpdateSnapshot::Build({}, Sample(TEXT("D:/Project")), Files);
	const auto* Map = Find(Result, TEXT("/Game/关卡/Map"));
	const auto* File = Find(Result, TEXT("/Game/配置/tuning.cn.v2.json"));
	TestTrue(TEXT("Map and project, engine and plugin mounts"), Result.IsComplete() && Result.Entries.Num() == 5
		&& Find(Result, TEXT("/Engine/Body")) && Find(Result, TEXT("/Controls/Gizmo")) && Find(Result, TEXT("/Demo/Menu"))
		&& Map && Map->Kind == EKind::Package && Map->ClassPath == TEXT("/Script/Engine.World")
		&& Map->SelectionReasons.Num() == 2 && Map->bDependenciesComplete);
	TestTrue(TEXT("One target may have both relations; exact duplicates collapse"), Map && Map->DirectDependencies.Num() == 5
		&& Map->DirectDependencies[0].TargetKey == TEXT("/Demo/Menu") && Map->DirectDependencies[0].Relation == ERelation::Hard
		&& Map->DirectDependencies[1].TargetKey == TEXT("/Demo/Menu") && Map->DirectDependencies[1].Relation == ERelation::Soft);
	TestTrue(TEXT("External and non-file are not records; graph still has both facts"), !Find(Result, TEXT("/Game/External"))
		&& !Find(Result, TEXT("/Script/Engine")) && Result.Exclusions.Num() == 2 && Result.TraversalOnly.Num() == 1
		&& Result.TraversalOnly[0].Key == TEXT("/Game/External") && Result.TraversalOnly[0].DirectDependencies.Num() == 1
		&& Result.TraversalOnly[0].DirectDependencies[0].TargetKey == TEXT("/Controls/Gizmo"));
	TestTrue(TEXT("UFS keeps all dots, merged reasons and unknown placement"), File && File->Kind == EKind::UFS
		&& File->SelectionReasons.Num() == 2 && File->Placement.PlannedChunk == INDEX_NONE
		&& File->Placement.VerifiedChunk == INDEX_NONE && File->SourceBytes == 17 && !File->SourceHash.IsEmpty());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateMappingConflictsTest, "HotUpdate.Core.Snapshot.MappingConflicts",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateMappingConflictsTest::RunTest(const FString& Parameters)
{
	using namespace HotUpdateSnapshotTests;
	FMemoryFiles Files;
	auto Inputs = Sample(TEXT("D:/Project"));
	const auto Build = [&] { return HotUpdateSnapshot::Build({}, Inputs, Files); };
	Inputs.Mounts.Add(TEXT("/Game"), TEXT("X:/Other/Content"));
	TestTrue(TEXT("One virtual mount, two physical roots"), Failed(Build(), TEXT("MountConflict"), TEXT("/Game")));
	Inputs.Mounts.Remove(TEXT("/Game"));
	Inputs.Mounts.Add(TEXT("/Alias/"), TEXT("D:/Project/Plugins/Demo/Content"));
	TestTrue(TEXT("Ambiguous physical mount"), Failed(Build(), TEXT("MountConflict"), TEXT("/Demo/Menu")));
	Inputs.Mounts.Remove(TEXT("/Alias/"));
	Inputs.Mounts.Remove(TEXT("/Demo/"));
	TestTrue(TEXT("Missing plugin mount"), Failed(Build(), TEXT("UnmappedPath"), TEXT("/Demo/Menu")));
	Inputs = Sample(TEXT("D:/Project"));
	Inputs.Packages[1].ClassPath = TEXT("/Script/Engine.world");
	TestTrue(TEXT("Case-only class conflict"), Failed(Build(), TEXT("KeyConflict"), TEXT("/Game/关卡/Map")));
	Inputs.Packages[1].ClassPath = Inputs.Packages[0].ClassPath;
	Inputs.Packages[1].HardDependencies[1] = TEXT("/Game/external");
	TestTrue(TEXT("Case-only edge conflict"), Failed(Build(), TEXT("KeyConflict"), TEXT("/Game/关卡/Map")));
	Inputs.Packages[1].HardDependencies = Inputs.Packages[0].HardDependencies;
	Inputs.Packages[1].LocalSourcePath = TEXT("D:/Project/Content/关卡/map.umap");
	TestTrue(TEXT("Case-only source conflict"), Failed(Build(), TEXT("SourceConflict"), TEXT("/Game/关卡/Map")));
	Inputs.Packages[1].LocalSourcePath = TEXT("D:/Project/Content/关卡/Map.uasset");
	TestTrue(TEXT("Same package, two different files"), Failed(Build(), TEXT("SourceConflict"), TEXT("/Game/关卡/Map")));
	Inputs.Packages[1].LocalSourcePath = TEXT("D:/Project/Content/关卡/Other.umap");
	TestTrue(TEXT("Wrong file for package"), Failed(Build(), TEXT("UnmappedPath"), TEXT("/Game/关卡/Map")));
	Inputs.Packages[1].PackageName.Reset();
	TestTrue(TEXT("No empty key"), !Build().IsComplete());
	Inputs = Sample(TEXT("D:/Project"));
	Inputs.UFSFiles.Add({ TEXT("D:/Project/Content/关卡/Map"), {} });
	TestTrue(TEXT("UFS and package cannot share a manifest key"), Failed(Build(), TEXT("KeyConflict"), TEXT("/Game/关卡/Map")));
	Inputs.UFSFiles.Pop();
	Inputs.UFSFiles.Add({ TEXT("D:/Project/Content/配置/TUNING.cn.v2.json"), {} });
	TestTrue(TEXT("Case-colliding files cannot silently replace one another"), !Build().IsComplete());
	for (const TCHAR* Path : {
		TEXT("D:/Project/Content2/Test.json"), TEXT("D:/Project/Content/../Escape/Test.json"),
		TEXT("D:/Project/Plugins/Demo/Content/Test.json"), TEXT("D:/Project/Engine/Content/Test.json"),
		TEXT("D:/Project/Content/Test.uasset"), TEXT("D:/Project/Content/Test.uexp"), TEXT("Content/Test.json") })
	{
		Inputs.UFSFiles = { { Path, {} } };
		const auto Result = Build();
		TestTrue(Path, !Result.IsComplete() && Result.Entries.IsEmpty() && !Result.Diagnostics.IsEmpty()
			&& Result.Diagnostics[0].Code == TEXT("UnmappedPath") && !Result.Diagnostics[0].ResourceKey.Contains(TEXT(":")));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateScopeDigestTest, "HotUpdate.Core.Snapshot.ScopeDigest",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateScopeDigestTest::RunTest(const FString& Parameters)
{
	using namespace HotUpdateSnapshotTests;
	FMemoryFiles Files;
	auto Inputs = FilesOnly(1);
	Inputs.Status = EStatus::Ready;
	Inputs.Rules.Assets = Inputs.Rules.NonAssets = EHotUpdateInputSource::Explicit;
	auto Hero = Package(TEXT("/Game/Hero"), TEXT("X:/Content/Hero.uasset"));
	Hero.RootReasons.Add({ EOrigin::Explicit, {} });
	Inputs.Packages.Add(Hero);
	const auto Digest = [&]()
	{
		const auto Snapshot = HotUpdateSnapshot::Build({}, Inputs, Files);
		TestTrue(TEXT("Valid scope sample"), Snapshot.IsComplete() && !Snapshot.ScopeDigest.IsEmpty());
		return Snapshot.ScopeDigest;
	};
	const auto Selected = Digest();
	Inputs.Packages[0].PackageName = TEXT("/Game/Icon");
	Inputs.Packages[0].LocalSourcePath = TEXT("X:/Content/Icon.uasset");
	TestTrue(TEXT("Same count, different explicitly selected package"), Selected != Digest());
	Inputs.Packages[0] = Hero;
	Inputs.UFSFiles[0].LocalSourcePath = TEXT("X:/Content/1.txt");
	TestTrue(TEXT("Same count, different explicitly selected UFS"), Selected != Digest());
	Inputs.Mounts[TEXT("/Game/")] = TEXT("D:/Mirror/Content/");
	Inputs.UFSFiles[0].LocalSourcePath = TEXT("D:/Mirror/Content/0.txt");
	Inputs.Packages[0].LocalSourcePath = TEXT("D:/Mirror/Content/Hero.uasset");
	Inputs.Packages.Add(Package(TEXT("/Game/Body"), TEXT("D:/Mirror/Content/Body.uasset")));
	TestTrue(TEXT("Move and dependency expansion are not new explicit selections"), Selected == Digest());
	Inputs.Rules.Assets = Inputs.Rules.NonAssets = EHotUpdateInputSource::Collected;
	Inputs.Packages[0].RootReasons[0].Origin = EOrigin::Collected;
	Inputs.UFSFiles[0].RootReasons[0].Origin = EOrigin::Collected;
	const auto Collected = Digest();
	Inputs.Packages.Pop();
	Inputs.UFSFiles.Reset();
	TestTrue(TEXT("Collected results are not a rule"), Collected != Selected && Collected == Digest());
	Inputs.Rules.Assets = EHotUpdateInputSource::Uncollected;
	Inputs.Rules.AlwaysCookDirectories.Add(TEXT("/Game"));
	Inputs.Packages[0].RootReasons = { { EOrigin::AlwaysCook, TEXT("/Game") } };
	const auto Directory = Digest();
	auto Body = Package(TEXT("/Game/Body"), TEXT("D:/Mirror/Content/Body.uasset"));
	Body.RootReasons = Inputs.Packages[0].RootReasons;
	Inputs.Packages.Add(Body);
	TestTrue(TEXT("Newly enumerated directory member leaves scope unchanged"), Directory == Digest());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdatePartialScanTest, "HotUpdate.Core.Snapshot.PartialScan",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdatePartialScanTest::RunTest(const FString& Parameters)
{
	using namespace HotUpdateSnapshotTests;
	struct FCountingFiles : FMemoryFiles
	{
		int32 Reads = 0;
		virtual FFileStatData Stat(const FString& Path) override
		{
			++Reads;
			return FMemoryFiles::Stat(Path);
		}
	} Files;
	FHotUpdateSnapshotControl Control;
	Control.MaxConcurrency = 1;
	auto Inputs = FilesOnly(0);
	const auto Build = [&] { return HotUpdateSnapshot::Build({}, Inputs, Files, Control); };
	TestTrue(TEXT("Completed empty input has a stable sequence"), !Build().MakeStableSequence().IsEmpty());
	Inputs = FilesOnly(3);
	for (const EStatus Status : { EStatus::RegistryTimedOut, EStatus::RegistryUnavailable, EStatus::Incomplete, EStatus::Cancelled })
	{
		Inputs.Status = Status;
		const auto Result = Build();
		TestTrue(TEXT("Preserve input failure, even with files"), Result.Status == Status && !Result.IsComplete()
			&& Result.Entries.IsEmpty() && !Result.Diagnostics.IsEmpty());
	}
	Inputs.Status = EStatus::UFSOnly;
	Inputs.Diagnostics.Add({ TEXT("RegistryChanged"), EHotUpdateDiagnosticSeverity::Error, TEXT("CollectInputs"),
		TEXT("/Game/Hero"), TEXT("registry"), TEXT("retry") });
	TestTrue(TEXT("An error cannot be hidden by a ready status"), Failed(Build(), TEXT("RegistryChanged"), TEXT("/Game/Hero")));
	Inputs = Sample(TEXT("X:/Project"));
	Inputs.Packages[0].bDependenciesComplete = false;
	TestTrue(TEXT("Incomplete query is not an empty leaf"), Failed(Build(), TEXT("IncompleteScan"), TEXT("/Game/关卡/Map")));
	Inputs = FilesOnly(3);
	Control.IsCancelled = [] { return true; };
	TestTrue(TEXT("Cancelled before any reads"), Build().Status == EStatus::Cancelled && Files.Reads == 0);
	Control.IsCancelled = [&] { return Files.Reads >= 2; };
	const auto Interrupted = Build();
	TestTrue(TEXT("Cancellation after first file stops later batches"), Interrupted.Status == EStatus::Cancelled
		&& Files.Reads == 2 && Interrupted.Entries.IsEmpty() && Interrupted.MakeStableSequence().IsEmpty());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateSourceRetryTest, "HotUpdate.Core.Snapshot.ReadRetry",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateSourceRetryTest::RunTest(const FString& Parameters)
{
	using namespace HotUpdateSnapshotTests;
	struct FScriptedFiles : FMemoryFiles
	{
		TArray<int64> Sizes;
		int32 Stats = 0;
		int32 Hashes = 0;
		bool bEmptyHash = false;
		bool bChangingTime = false;

		virtual FFileStatData Stat(const FString& Path) override
		{
			const int32 Index = Stats++;
			if (!Sizes.IsValidIndex(Index))
			{
				return {};
			}
			return FFileStatData({}, {}, FDateTime(bChangingTime ? Index : 0), Sizes[Index], false, false);
		}

		virtual FString Hash(const FString& Path, const FHotUpdateSnapshotControl& Control) override
		{
			++Hashes;
			return bEmptyHash ? FString() : FString::Printf(TEXT("%040d"), Hashes);
		}
	} Files;
	const auto Build = [&](TArray<int64> Sizes)
	{
		Files.Stats = Files.Hashes = 0;
		Files.Sizes = MoveTemp(Sizes);
		return HotUpdateSnapshot::Build({}, FilesOnly(1), Files);
	};
	const FString Key = TEXT("/Game/0.txt");
	TestTrue(TEXT("Missing file, no hash"), Failed(Build({}), TEXT("FileStatFailed"), Key) && Files.Hashes == 0);
	TestTrue(TEXT("Negative size, no hash"), Failed(Build({-1}), TEXT("FileStatFailed"), Key) && Files.Hashes == 0);
	TestTrue(TEXT("Disappeared during read"), Failed(Build({12}), TEXT("FileStatFailed"), Key) && Files.Hashes == 1);
	Files.bEmptyHash = true;
	TestTrue(TEXT("No hash even for zero bytes is an error"), Failed(Build({0, 0}), TEXT("FileHashFailed"), Key));
	Files.bEmptyHash = false;
	const auto Recovered = Build({10, 11, 11, 11});
	TestTrue(TEXT("A single retry discards the first hash and size"), Recovered.IsComplete() && Files.Hashes == 2
		&& Files.Stats == 4 && Recovered.Entries.Num() == 1 && Recovered.Entries[0].SourceBytes == 11
		&& Recovered.Entries[0].SourceHash == FString::Printf(TEXT("%040d"), 2));
	TestTrue(TEXT("Two changes block, no third attempt"), Failed(Build({1, 2, 2, 3, 3, 3}), TEXT("SourceChanged"), Key)
		&& Files.Hashes == 2 && Files.Stats == 4);
	Files.bChangingTime = true;
	TestTrue(TEXT("Same size, different mtime"), Failed(Build({9, 9, 9, 9}), TEXT("SourceChanged"), Key)
		&& Files.Hashes == 2 && Files.Stats == 4);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateHashBatchTest, "HotUpdate.Core.Snapshot.BoundedOutOfOrder",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateHashBatchTest::RunTest(const FString& Parameters)
{
	using namespace HotUpdateSnapshotTests;
	struct FOrderedFiles : FMemoryFiles
	{
		FCriticalSection Mutex;
		FEventRef FirstStarted;
		FEventRef SecondFinished;
		TArray<FString> Finished;
		int32 Active = 0;
		int32 Peak = 0;
		bool bReverseFirstTwo = false;

		virtual FString Hash(const FString& Path, const FHotUpdateSnapshotControl& Control) override
		{
			const FString Name = FPaths::GetBaseFilename(Path);
			{
				FScopeLock Lock(&Mutex);
				Peak = FMath::Max(Peak, ++Active);
			}
			// 两个事件强制第一批乱序；超时为测试失败，不依赖 Sleep 猜测调度顺序。
			bool bReady = true;
			if (bReverseFirstTwo && Name == TEXT("0"))
			{
				FirstStarted->Trigger();
				bReady = SecondFinished->Wait(5000);
			}
			if (bReverseFirstTwo && Name == TEXT("1"))
			{
				bReady = FirstStarted->Wait(5000);
			}
			{
				FScopeLock Lock(&Mutex);
				Finished.Add(Name);
				--Active;
			}
			if (bReverseFirstTwo && Name == TEXT("1"))
			{
				SecondFinished->Trigger();
			}
			return bReady ? FString::Printf(TEXT("%040d"), static_cast<int32>(Name[0])) : FString();
		}
	};
	auto Inputs = FilesOnly(7);
	FHotUpdateSnapshotControl Control;
	Control.MaxConcurrency = 1;
	FOrderedFiles SerialFiles;
	const auto Serial = HotUpdateSnapshot::Build({}, Inputs, SerialFiles, Control);
	Algo::Reverse(Inputs.UFSFiles);
	Control.MaxConcurrency = 2;
	FOrderedFiles ParallelFiles;
	ParallelFiles.bReverseFirstTwo = true;
	const auto Parallel = HotUpdateSnapshot::Build({}, Inputs, ParallelFiles, Control);
	TestTrue(TEXT("Seven reads, two in flight, joined before return"), SerialFiles.Peak == 1 && ParallelFiles.Peak == 2
		&& ParallelFiles.Active == 0 && ParallelFiles.Finished.Num() == 7 && ParallelFiles.Finished[0] == TEXT("1")
		&& ParallelFiles.Finished[1] == TEXT("0"));
	TestTrue(TEXT("Hash belongs to its key despite reversed completion and input order"), Serial.IsComplete()
		&& Parallel.IsComplete() && Serial.MakeStableSequence() == Parallel.MakeStableSequence());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateDiskHashTest, "HotUpdate.Core.Snapshot.DiskHashParity",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateDiskHashTest::RunTest(const FString& Parameters)
{
	using namespace HotUpdateSnapshotTests;
	if (!TestTrue(TEXT("Runtime reference runs on game thread"), IsInGameThread()))
	{
		return false;
	}
	IFileManager& Manager = IFileManager::Get();
	const FString Directory = FPaths::ConvertRelativePathToFull(FPaths::AutomationTransientDir()
		/ FGuid::NewGuid().ToString(EGuidFormats::Digits));
	if (!TestTrue(TEXT("New test directory"), !Manager.DirectoryExists(*Directory) && Manager.MakeDirectory(*Directory, true)))
	{
		return false;
	}
	FHotUpdateProjectInputs Inputs;
	Inputs.Status = EStatus::UFSOnly;
	Inputs.Mounts.Add(TEXT("/Game/"), Directory);
	ON_SCOPE_EXIT
	{
		for (const auto& File : Inputs.UFSFiles)
		{
			Manager.Delete(*File.LocalSourcePath);
		}
		Manager.DeleteDirectory(*Directory, false, false);
	};
	for (const int32 Size : { 0, 19, 1024 * 1024 + 37 })
	{
		TArray64<uint8> Data;
		Data.SetNumUninitialized(Size);
		for (int32 Index = 0; Index < Size; ++Index)
		{
			Data[Index] = static_cast<uint8>((Index * 17 + Index / 7) & 255);
		}
		const FString File = Directory / FString::Printf(TEXT("%d.bin"), Size);
		Inputs.UFSFiles.Add({ File, { { EOrigin::Explicit, {} } } });
		if (!TestTrue(TEXT("Write binary fixture"), FFileHelper::SaveArrayToFile(Data, *File) && Manager.FileSize(*File) == Size))
		{
			return false;
		}
	}
	FHotUpdateSnapshotControl Serial;
	Serial.MaxConcurrency = 1;
	const auto Reference = FHotUpdateSourceSnapshotBuilder::Build({}, Inputs, Serial);
	const auto Parallel = FHotUpdateSourceSnapshotBuilder::Build({}, Inputs);
	const auto Worker = Async(EAsyncExecution::Thread, [&]
	{
		return FHotUpdateSourceSnapshotBuilder::Build({}, Inputs, Serial);
	}).Get();
	TestTrue(TEXT("UFS-only, identical complete serial/parallel/worker snapshots"), Reference.Status == EStatus::UFSOnly
		&& Parallel.IsComplete() && Worker.IsComplete() && Worker.Entries.Num() == 3
		&& Reference.MakeStableSequence() == Parallel.MakeStableSequence()
		&& Reference.MakeStableSequence() == Worker.MakeStableSequence());
	for (const auto& File : Inputs.UFSFiles)
	{
		const FString Key = TEXT("/Game/") + FPaths::GetCleanFilename(File.LocalSourcePath);
		const auto* Entry = Find(Worker, *Key);
		const FString Hash = UHotUpdateFileUtils::CalculateFileHash(File.LocalSourcePath);
		TestTrue(*Key, Entry && Entry->SourceBytes == Manager.FileSize(*File.LocalSourcePath) && Hash.Len() == 40
			&& Entry->SourceHash.Equals(Hash, ESearchCase::CaseSensitive));
	}
	const auto* Empty = Find(Worker, TEXT("/Game/0.bin"));
	TestTrue(TEXT("Legitimate zero bytes and lowercase SHA-1"), Empty && Empty->SourceBytes == 0
		&& Empty->SourceHash.Equals(TEXT("da39a3ee5e6b4b0d3255bfef95601890afd80709"), ESearchCase::CaseSensitive));
	const auto Missing = Async(EAsyncExecution::Thread, [&]
	{
		auto Invalid = Inputs;
		Invalid.UFSFiles = { { Directory / TEXT("absent.bin"), {} } };
		return FHotUpdateSourceSnapshotBuilder::Build({}, Invalid, Serial);
	}).Get();
	TestTrue(TEXT("Worker cannot turn missing disk file into an empty file"), Failed(Missing, TEXT("FileStatFailed"), TEXT("/Game/absent.bin")));
	return true;
}

#endif
