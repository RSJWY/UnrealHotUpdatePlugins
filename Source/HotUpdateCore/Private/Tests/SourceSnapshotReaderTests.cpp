// Copyright czm. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS

#include "Snapshot/SourceSnapshotReader.h"
#include "Async/Async.h"
#include "Core/HotUpdateTypes.h"
#include "Dependencies/DependencyGraph.h"
#include "HAL/FileManager.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/SecureHash.h"

namespace HotUpdateSnapshotReaderTests
{
	using FReader = FHotUpdateSourceSnapshotReader;
	using FResult = FHotUpdateSnapshotReadResult;
	using EKind = EHotUpdateSourceKind;
	using EOrigin = EHotUpdateInputOrigin;

	static const FString Base = TEXT(R"({
		"version":{"version":"1.0.0","platform":"Windows","assetFormat":"pak","timestamp":0},
		"baseVersion":"1.0.0","containers":[],
		"files":[
			{"filePath":"/Game/Map","fileSize":3,"fileHash":"a9993e364706816aba3e25717850c26c9cd0d89d","source":"base","chunkId":7},
			{"filePath":"/Game/tuning.cn.json","fileSize":0,"fileHash":"da39a3ee5e6b4b0d3255bfef95601890afd80709"},
			{"filePath":"/Game/Body","fileSize":3,"fileHash":"a9993e364706816aba3e25717850c26c9cd0d89d"}
		]})");

	static FHotUpdateSnapshotReadOptions BuildOptions()
	{
		FHotUpdateSnapshotReadOptions Options;
		Options.Mode = EHotUpdateSnapshotReadMode::Build;
		Options.ExpectedVersion = TEXT("1.0.0");
		Options.ExpectedPlatform = TEXT("Windows");
		return Options;
	}

	static bool Save(const FString& Path, const FString& Text, bool bBOM = false)
	{
		return FFileHelper::SaveStringToFile(Text, *Path, bBOM ? FFileHelper::EEncodingOptions::ForceUTF8
			: FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
	}

	struct FFixture
	{
		const FGuid Id = FGuid::NewGuid();
		const FString Directory = FReader::GetTestDirectory(Id);
		const FString Main = Directory / TEXT("filemanifest.json");
		const FString Extension = Directory / TEXT("BuildInfo/SourceSnapshot.json");
		bool bOwned = false;

		bool Create(const FString& Text = Base)
		{
			auto& Files = IFileManager::Get();
			bOwned = !Directory.IsEmpty() && !Files.DirectoryExists(*Directory) && Files.MakeDirectory(*Directory, true);
			return bOwned && Save(Main, Text, true);
		}

		~FFixture()
		{
			if (bOwned)
			{
				auto& Files = IFileManager::Get();
				Files.Delete(*Extension);
				Files.DeleteDirectory(*FPaths::GetPath(Extension));
				Files.Delete(*Main);
				for (const TCHAR* Name : { TEXT("Map.umap"), TEXT("Body.uasset"), TEXT("tuning.cn.json") })
				{
					Files.Delete(*(Directory / Name));
				}
				Files.DeleteDirectory(*Directory); // 非递归，只清理本用例创建的文件
			}
		}

		FHotUpdateSourceSnapshot Scan() const
		{
			const FString MapPath = Directory / TEXT("Map.umap");
			const FString BodyPath = Directory / TEXT("Body.uasset");
			const FString FilePath = Directory / TEXT("tuning.cn.json");
			if (!Save(MapPath, TEXT("abc")) || !Save(BodyPath, TEXT("abc")) || !Save(FilePath, TEXT("")))
			{
				return {};
			}
			FHotUpdateProjectInputs Inputs;
			Inputs.Status = EHotUpdateInputStatus::Ready;
			Inputs.Mounts.Add(TEXT("/Game/"), Directory);
			Inputs.Rules.MapsToCook = { TEXT("/Game/Map") };
			Inputs.Rules.AlwaysCookDirectories = { TEXT("/Game") };
			Inputs.Rules.StageAsUFSDirectories = { TEXT("/Game") };
			FHotUpdateInputPackage Map;
			Map.PackageName = TEXT("/Game/Map");
			Map.LocalSourcePath = MapPath;
			Map.ClassPath = TEXT("/Script/Engine.World");
			Map.bDependenciesComplete = true;
			Map.RootReasons = { { EOrigin::AlwaysCook, TEXT("/Game") }, { EOrigin::MapsToCook, Map.PackageName } };
			Map.HardDependencies = { TEXT("/Script/Engine"), TEXT("/Game/External") };
			Map.SoftDependencies = { TEXT("/Game/Body") };
			FHotUpdateInputPackage External;
			External.PackageName = TEXT("/Game/External");
			External.Kind = EHotUpdateInputPackageKind::External;
			External.bDependenciesComplete = true;
			External.HardDependencies = { TEXT("/Game/Body") };
			Inputs.TraversalOnly.Add(External);
			FHotUpdateInputPackage Body;
			Body.PackageName = TEXT("/Game/Body");
			Body.LocalSourcePath = BodyPath;
			Body.bDependenciesComplete = true;
			Body.HardDependencies = { Map.PackageName };
			Inputs.Packages = { Map, Body };
			Inputs.UFSFiles.Add({ FilePath, { { EOrigin::StageAsUFS, TEXT("/Game") }, { EOrigin::Explicit, {} } } });
			Inputs.Exclusions = {
				{ External.PackageName, EHotUpdateInputExclusion::External, {} },
				{ TEXT("/Script/Engine"), EHotUpdateInputExclusion::NonFile, {} },
				{ TEXT("/Game/Never/X"), EHotUpdateInputExclusion::NeverCook, TEXT("/Game/Never") },
				{ TEXT("/Game/Editor/X"), EHotUpdateInputExclusion::EditorContent, TEXT("bSkipEditorContent") }
			};
			FHotUpdateBuildRequest Request;
			Request.TargetVersion = TEXT("1.0.0");
			Request.TextureFormat = EHotUpdateBuildTextureFormat::ASTC;
			auto Snapshot = FHotUpdateSourceSnapshotBuilder::Build(Request, Inputs);
			if (Snapshot.Entries.Num() == 3)
			{
				Snapshot.Entries[1].Placement = { 4, 9 };
				Snapshot.Diagnostics.Add({ TEXT("Private"), EHotUpdateDiagnosticSeverity::Warning,
					TEXT("Scan"), Directory, TEXT("DO_NOT_PERSIST"), {} });
			}
			return Snapshot;
		}
	};

	struct FStamp
	{
		FString Hash;
		FDateTime Time;

		explicit FStamp(const FString& Path)
			: Time(IFileManager::Get().GetTimeStamp(*Path))
		{
			TArray<uint8> Raw;
			if (FFileHelper::LoadFileToArray(Raw, *Path) && !Raw.IsEmpty())
			{
				Hash = FSHA1::HashBuffer(Raw.GetData(), Raw.Num()).ToString().ToLower();
			}
		}

		bool Unchanged(const FString& Path) const
		{
			const FStamp Now(Path);
			return !Hash.IsEmpty() && Hash == Now.Hash && Time == Now.Time;
		}
	};

	static bool Failed(const FResult& Result)
	{
		return !Result.bSuccess && !Result.bUsedExtension && !Result.Manifest && Result.LegacyChunkIds.IsEmpty()
			&& Result.Snapshot.Entries.IsEmpty() && !Result.Snapshot.IsComplete() && !Result.Diagnostics.IsEmpty()
			&& Result.Diagnostics[0].Severity == EHotUpdateDiagnosticSeverity::Error;
	}

	static bool Unknown(const FResult& Result)
	{
		const auto Graph = FHotUpdateDependencyGraph::Build(Result.Snapshot, EHotUpdateBuildDependency::IncludeAll);
		return Result.bSuccess && !Result.bUsedExtension && Result.Snapshot.IsComplete()
			&& Result.Snapshot.ScopeDigest.IsEmpty() && Graph.GetState() == EHotUpdateDependencyState::Unknown
			&& Graph.GetEdges().IsEmpty() && Graph.GetRoots().IsEmpty();
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateLegacyFallbackTest, "HotUpdate.Core.Snapshot.LegacyFallback",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateLegacyFallbackTest::RunTest(const FString& Parameters)
{
	using namespace HotUpdateSnapshotReaderTests;
	FFixture Run;
	if (!TestTrue(TEXT("Fresh legacy fixture"), Run.Create()))
	{
		return false;
	}
	const FStamp Stamp(Run.Main);
	const auto Options = BuildOptions();
	const auto Legacy = FReader::Read(Run.Main, Options);
	TestTrue(TEXT("Raw hash includes BOM; pre-kind full base with no containers"), Unknown(Legacy)
		&& Legacy.Manifest && Legacy.Manifest->Containers.IsEmpty() && Legacy.BaseVersion == TEXT("1.0.0")
		&& Legacy.AssetFormat == TEXT("pak") && Legacy.FileManifestHash == Stamp.Hash && Stamp.Unchanged(Run.Main)
		&& !IFileManager::Get().DirectoryExists(*FPaths::GetPath(Run.Extension)));
	TestTrue(TEXT("Legacy chunkId is not evidence of either planned or verified chunk"),
		Legacy.Snapshot.Entries.Num() == 3 && Legacy.LegacyChunkIds.Num() == 1
		&& Legacy.LegacyChunkIds.FindRef(TEXT("/Game/Map")) == 7 && Legacy.Snapshot.Entries[1].Key == TEXT("/Game/Map")
		&& Legacy.Snapshot.Entries[1].Placement.PlannedChunk == INDEX_NONE
		&& Legacy.Snapshot.Entries[1].Placement.VerifiedChunk == INDEX_NONE);
	const FString Assets = TEXT(R"({"versionInfo":{"versionString":"1.0.0"},"assets":[
		{"path":"/Game/目录/Map.umap","size":5,"hash":"old"},
		{"path":"/Game/目录/Icon.uasset","size":1,"hash":"new"},
		{"path":"/Game/目录/tuning.cn.json","size":0,"hash":"empty"}]})");
	if (!TestTrue(TEXT("Assets-only sample"), Save(Run.Main, Assets)))
	{
		return false;
	}
	const auto Old = FReader::Read(Run.Main);
	TestTrue(TEXT("versionInfo and assets still compare without renaming or guessing platform"), Unknown(Old)
		&& Old.Snapshot.Version == TEXT("1.0.0") && Old.Platform.IsEmpty() && !Old.Manifest
		&& Old.Snapshot.Entries.Num() == 3 && Old.Snapshot.Entries[0].Kind == EKind::Package
		&& Old.Snapshot.Entries[1].Key == TEXT("/Game/目录/Map.umap") && Old.Snapshot.Entries[1].Kind == EKind::Package
		&& Old.Snapshot.Entries[2].Kind == EKind::UFS && Old.Snapshot.Entries[2].SourceBytes == 0);
	TestTrue(TEXT("Compare-only cannot build"), Failed(FReader::Read(Run.Main, Options)));
	const FString FilesOnly = Base.Replace(TEXT("\"baseVersion\":\"1.0.0\",\"containers\":[],"), TEXT(""));
	if (!TestTrue(TEXT("Files-only sample"), FilesOnly != Base && Save(Run.Main, FilesOnly)))
	{
		return false;
	}
	const auto Compared = FReader::Read(Run.Main);
	TestTrue(TEXT("Current sources still comparable"), Unknown(Compared) && !Compared.Manifest
		&& Compared.BaseVersion.IsEmpty() && Compared.Snapshot.Entries.Num() == 3
		&& Failed(FReader::Read(Run.Main, Options)));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateManifestValidationTest, "HotUpdate.Core.Snapshot.ManifestValidation",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateManifestValidationTest::RunTest(const FString& Parameters)
{
	using namespace HotUpdateSnapshotReaderTests;
	FFixture Run;
	if (!TestTrue(TEXT("Fresh negative fixture"), Run.Create()))
	{
		return false;
	}
	auto Options = BuildOptions();
	Options.ExpectedPlatform = TEXT("Linux");
	const auto WrongPlatform = FReader::Read(Run.Main, Options);
	TestTrue(TEXT("Platform mismatch"), Failed(WrongPlatform) && WrongPlatform.Diagnostics[0].Code == TEXT("PlatformMismatch"));
	Options = BuildOptions();
	Options.ExpectedVersion = TEXT("2.0");
	const auto WrongVersion = FReader::Read(Run.Main, Options);
	TestTrue(TEXT("Direct baseline mismatch"), Failed(WrongVersion) && WrongVersion.Diagnostics[0].Code == TEXT("VersionMismatch"));
	Options = BuildOptions();
	Options.Mode = static_cast<EHotUpdateSnapshotReadMode>(255);
	TestTrue(TEXT("Invalid mode is not compare"), Failed(FReader::Read(Run.Main, Options)));
	Options = BuildOptions();
	Options.ExpectedVersion.Reset();
	Options.ExpectedPlatform.Reset();
	const auto Reject = [&](const TCHAR* What, const TCHAR* From, const TCHAR* To)
	{
		const FString Broken = Base.Replace(From, To, ESearchCase::CaseSensitive);
		TestTrue(What, Broken != Base && Save(Run.Main, Broken) && Failed(FReader::Read(Run.Main, Options)));
	};
	Reject(TEXT("Truncated JSON"), TEXT("]}"), TEXT("]"));
	Reject(TEXT("Duplicate field after unescaping"), TEXT("\"fileSize\":0"), TEXT("\"fileSize\":7,\"file\\u0053ize\":0"));
	Reject(TEXT("Duplicate fields in root"), TEXT("\"containers\":[]"), TEXT("\"containers\":[0],\"containers\":[]"));
	Reject(TEXT("Duplicate normalized key"), TEXT("/Game/Body"), TEXT("\\\\Game\\\\Map"));
	Reject(TEXT("Case-only key collision"), TEXT("/Game/Body"), TEXT("/game/map"));
	Reject(TEXT("Legacy package alias must not conceal a conflicting source"), TEXT("/Game/Body"), TEXT("/Game/Map.umap"));
	Reject(TEXT("Invalid version syntax"), TEXT("1.0.0"), TEXT("1..0"));
	Reject(TEXT("Version overflow"), TEXT("1.0.0"), TEXT("2147483648.1"));
	Reject(TEXT("Missing platform"), TEXT("\"platform\":\"Windows\","), TEXT(""));
	Reject(TEXT("Unknown format"), TEXT("\"pak\""), TEXT("\"other\""));
	Reject(TEXT("String package kind"), TEXT("\"containers\""), TEXT("\"packageKind\":\"0\",\"containers\""));
	Reject(TEXT("Bad container field"), TEXT("\"containers\":[]"), TEXT("\"containers\":{}"));
	Reject(TEXT("Missing array"), TEXT("\"containers\":[],"), TEXT(""));
	Reject(TEXT("Wrong record type"), TEXT("\"files\":["), TEXT("\"files\":[true,"));
	Reject(TEXT("Absolute key"), TEXT("/Game/Body"), TEXT("C:/Private/Body"));
	Reject(TEXT("UNC key"), TEXT("/Game/Body"), TEXT("//server/share/Body"));
	Reject(TEXT("Traversal"), TEXT("/Game/Body"), TEXT("/Game/../Body"));
	Reject(TEXT("Empty key"), TEXT("/Game/Body"), TEXT(""));
	Reject(TEXT("Negative size"), TEXT("\"fileSize\":0"), TEXT("\"fileSize\":-1"));
	Reject(TEXT("Fractional size"), TEXT("\"fileSize\":0"), TEXT("\"fileSize\":1.000000000000000001"));
	Reject(TEXT("Unsafe integer"), TEXT("\"fileSize\":0"), TEXT("\"fileSize\":9007199254740993"));
	Reject(TEXT("Boolean size"), TEXT("\"fileSize\":0"), TEXT("\"fileSize\":false"));
	Reject(TEXT("String size"), TEXT("\"fileSize\":0"), TEXT("\"fileSize\":\"0\""));
	Reject(TEXT("Hash type"), TEXT("\"da39a3ee5e6b4b0d3255bfef95601890afd80709\""), TEXT("123"));
	Reject(TEXT("Hash content"), TEXT("da39a3ee"), TEXT("zz39a3ee"));
	Reject(TEXT("Overflow chunkId"), TEXT("\"chunkId\":7"), TEXT("\"chunkId\":2147483648"));
	Reject(TEXT("Patch disguised as base"), TEXT("\"baseVersion\":\"1.0.0\""), TEXT("\"baseVersion\":\"0.9\""));
	Reject(TEXT("No kind but patch summary"), TEXT("\"baseVersion\":\"1.0.0\""), TEXT("\"diffSummary\":{}"));
	TestTrue(TEXT("Empty sources cannot build"), Save(Run.Main, Base.Left(Base.Find(TEXT("\"files\""))) + TEXT("\"files\":[]}"))
		&& Failed(FReader::Read(Run.Main, Options)));
	TestTrue(TEXT("Old full base can supply its own version"), Save(Run.Main,
		Base.Replace(TEXT("\"baseVersion\":\"1.0.0\","), TEXT(""))) && FReader::Read(Run.Main, Options).BaseVersion == TEXT("1.0.0"));
	TestTrue(TEXT("No read path ever created BuildInfo"), !IFileManager::Get().DirectoryExists(*FPaths::GetPath(Run.Extension)));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateContainerHistoryTest, "HotUpdate.Core.Snapshot.ContainerHistory",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateContainerHistoryTest::RunTest(const FString& Parameters)
{
	using namespace HotUpdateSnapshotReaderTests;
	const FString Io = TEXT(R"({"containerName":"pakchunk1","containerType":"patch","originVersion":"1.0.0",
		"pakPath":"Paks/pakchunk1.pak","pakSize":1,"pakHash":"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
		"utocPath":"Paks/pakchunk1.utoc","utocSize":2,"utocHash":"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb",
		"ucasPath":"Paks/pakchunk1.ucas","ucasSize":3,"ucasHash":"cccccccccccccccccccccccccccccccccccccccc",
		"additionalFiles":[
			{"path":"Paks/pakchunk1_s1.ucas","size":4,"hash":"dddddddddddddddddddddddddddddddddddddddd"},
			{"path":"Paks/pakchunk1.sig","size":5,"hash":"eeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeee"}]})");
	const FString Pak = TEXT(R"({"containerName":"pakchunk999","containerType":"patch","originVersion":"1.0.0",
		"pakPath":"Paks/pakchunk999.pak","pakSize":6,"pakHash":"ffffffffffffffffffffffffffffffffffffffff"})");
	const FString Containers = TEXT("[") + Io + TEXT(",") + Pak + TEXT("]");
	const FString Minimal = Base.Replace(TEXT("\"pak\""), TEXT("\"iostore\""))
		.Replace(TEXT("[]"), *Containers).Replace(TEXT("\"base\""), TEXT("\"patch\""));
	FFixture Run;
	if (!TestTrue(TEXT("Pre-kind minimal base"), Run.Create(Minimal)))
	{
		return false;
	}
	auto Options = BuildOptions();
	const auto First = FReader::Read(Run.Main, Options);
	TestTrue(TEXT("Patch source in a minimal base is not a patch version"), Unknown(First) && First.Manifest
		&& First.Manifest->PackageKind == EHotUpdatePackageKind::Base && First.Manifest->Containers.Num() == 2
		&& First.AssetFormat == TEXT("iostore") && First.Snapshot.AssetFormat == EHotUpdateBuildContainerMode::IoStore
		&& First.Manifest->Containers[0].AdditionalFiles.Num() == 2 && First.Manifest->Containers[1].UtocFile.Path.IsEmpty());
	const FString Current = Pak.Replace(TEXT("1.0.0"), TEXT("1.0.2")).Replace(TEXT("pakchunk999"), TEXT("Patch_1.0.2_P"))
		.Replace(TEXT("\"patch\""), TEXT("\"patch_pak\""));
	const FString Chain = Minimal.Replace(TEXT("\"version\":\"1.0.0\""), TEXT("\"version\":\"1.0.2\""))
		.Replace(TEXT("\"containers\":"), TEXT("\"packageKind\":1,\"containers\":"))
		.Replace(*Containers, *(Containers.LeftChop(1) + TEXT(",") + Current + TEXT("]")));
	Options.ExpectedVersion = TEXT("1.0.2");
	if (!TestTrue(TEXT("Chain fixture"), Save(Run.Main, Chain)))
	{
		return false;
	}
	const FStamp Before(Run.Main);
	const auto History = FReader::Read(Run.Main, Options);
	if (!TestTrue(TEXT("Direct version, original base and raw file unchanged"), Unknown(History) && History.Manifest
		&& History.Manifest->PackageKind == EHotUpdatePackageKind::Patch && History.Manifest->Containers.Num() == 3
		&& History.BaseVersion == TEXT("1.0.0") && History.Snapshot.Version == TEXT("1.0.2") && Before.Unchanged(Run.Main)))
	{
		return false;
	}
	const auto& Items = History.Manifest->Containers;
	TestTrue(TEXT("Order and sidecars are immutable"), Items[0].ContainerName == TEXT("pakchunk1")
		&& Items[1].ContainerName == TEXT("pakchunk999") && Items[2].ContainerName == TEXT("Patch_1.0.2_P")
		&& Items[0].OriginVersion == TEXT("1.0.0") && Items[2].OriginVersion == TEXT("1.0.2")
		&& Items[0].AdditionalFiles.Num() == 2 && Items[0].AdditionalFiles[0].Path == TEXT("Paks/pakchunk1_s1.ucas")
		&& Items[0].AdditionalFiles[1].Size == 5 && Items[0].GetTotalSize() == 15);
	const auto Reject = [&](const TCHAR* What, const TCHAR* From, const TCHAR* To)
	{
		const FString Broken = Chain.Replace(From, To);
		TestTrue(What, Broken != Chain && Save(Run.Main, Broken) && Failed(FReader::Read(Run.Main, Options)));
	};
	Reject(TEXT("Missing kind and different original base"), TEXT("\"packageKind\":1,"), TEXT(""));
	Reject(TEXT("No original base for patch"), TEXT("\"baseVersion\":\"1.0.0\","), TEXT(""));
	Reject(TEXT("Invalid origin"), TEXT("\"originVersion\":\"1.0.0\""), TEXT("\"originVersion\":\"X\""));
	Reject(TEXT("Origin preceding program base"), TEXT("\"originVersion\":\"1.0.0\""), TEXT("\"originVersion\":\"0.9.0\""));
	Reject(TEXT("Origin after the baseline"), TEXT("\"originVersion\":\"1.0.0\""), TEXT("\"originVersion\":\"1.0.3\""));
	Reject(TEXT("Incomplete IoStore triple"), TEXT("\"ucasHash\""), TEXT("\"ignored\""));
	Reject(TEXT("Companion path mismatch"), TEXT("Paks/pakchunk1.utoc"), TEXT("Paks/other.utoc"));
	Reject(TEXT("Duplicate additional file"), TEXT("Paks/pakchunk1.sig"), TEXT("Paks/pakchunk1.pak"));
	Reject(TEXT("Unsafe companion"), TEXT("Paks/pakchunk1.sig"), TEXT("../secret.sig"));
	Reject(TEXT("Non-numeric companion size"), TEXT("\"size\":5"), TEXT("\"size\":\"5\""));
	Reject(TEXT("Invalid primary hash"), TEXT("aaaaaaaa"), TEXT("gggggggg"));
	Reject(TEXT("Wrong format"), TEXT("\"iostore\""), TEXT("\"pak\""));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateExtensionRoundTripTest, "HotUpdate.Core.Snapshot.ExtensionRoundTrip",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateExtensionRoundTripTest::RunTest(const FString& Parameters)
{
	using namespace HotUpdateSnapshotReaderTests;
	FFixture Run;
	if (!TestTrue(TEXT("Isolated directory"), Run.Create()))
	{
		return false;
	}
	const FStamp Before(Run.Main);
	const auto Original = Run.Scan();
	FString Error;
	if (!TestTrue(TEXT("Write a real B snapshot only by explicit request"),
		Original.IsComplete() && FReader::WriteTestExtension(Run.Id, Original, Error) && Error.IsEmpty()))
	{
		AddError(Error.IsEmpty() ? TEXT("Source scan did not complete") : Error);
		return false;
	}
	const FStamp Extension(Run.Extension);
	FString Text;
	TestTrue(TEXT("No local paths or diagnostic payload"), FFileHelper::LoadFileToString(Text, *Run.Extension)
		&& !Text.Contains(Run.Directory) && !Text.Contains(TEXT("LocalSourcePath")) && !Text.Contains(TEXT("DO_NOT_PERSIST")));
	const auto Loaded = Async(EAsyncExecution::Thread, [Path = Run.Main]
	{
		return FReader::Read(Path, BuildOptions());
	}).Get();
	if (!TestTrue(TEXT("Byte-identical sequence, including complete roots, traversal and exclusions"),
		Loaded.bSuccess && Loaded.bUsedExtension && Loaded.Snapshot.Entries.Num() == 3
		&& Loaded.Snapshot.MakeStableSequence() == Original.MakeStableSequence()
		&& Loaded.FileManifestHash == Before.Hash && Loaded.Diagnostics.IsEmpty()))
	{
		return false;
	}
	const auto Graph = FHotUpdateDependencyGraph::Build(Loaded.Snapshot, EHotUpdateBuildDependency::IncludeAll);
	const auto& Map = Loaded.Snapshot.Entries[1];
	TestTrue(TEXT("Graph reconstructed only from history"), Graph.IsComplete() && Graph.GetEdges().Num() == 5
		&& Graph.GetRoots().Num() == 2 && Graph.GetSelectedKeys().Num() == 3
		&& Map.SelectionReasons.Num() == 2 && Map.LocalSourcePath.IsEmpty()
		&& Map.Placement.PlannedChunk == 4 && Map.Placement.VerifiedChunk == 9
		&& Loaded.LegacyChunkIds.FindRef(Map.Key) == 7);
	auto Disabled = BuildOptions();
	Disabled.bReadExtension = false;
	const auto Plain = FReader::Read(Run.Main, Disabled);
	TestTrue(TEXT("Opt-out still compares all source records without guessed history"), Unknown(Plain)
		&& Plain.Snapshot.Entries.Num() == 3 && Plain.Snapshot.Entries[1].SelectionReasons.IsEmpty()
		&& Plain.Snapshot.Entries[1].Placement.VerifiedChunk == INDEX_NONE);
	TestTrue(TEXT("Never overwrite existing history or touch the main file"),
		!FReader::WriteTestExtension(Run.Id, Original, Error) && !Error.IsEmpty()
		&& Extension.Unchanged(Run.Extension) && Before.Unchanged(Run.Main));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateExtensionFallbackTest, "HotUpdate.Core.Snapshot.ExtensionFallback",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateExtensionFallbackTest::RunTest(const FString& Parameters)
{
	using namespace HotUpdateSnapshotReaderTests;
	FFixture Run;
	FString Error, Text;
	if (!TestTrue(TEXT("Isolated history sample"), Run.Create() && FReader::WriteTestExtension(Run.Id, Run.Scan(), Error)
		&& FFileHelper::LoadFileToString(Text, *Run.Extension)))
	{
		return false;
	}
	const FStamp Before(Run.Main);
	auto Disabled = BuildOptions();
	Disabled.bReadExtension = false;
	const auto Plain = FReader::Read(Run.Main, Disabled);
	const auto Fallback = [&](const TCHAR* What, const FString& Broken)
	{
		if (!TestTrue(What, Broken != Text && Save(Run.Extension, Broken)))
		{
			return;
		}
		const FStamp Stamp(Run.Extension);
		const auto Result = FReader::Read(Run.Main, BuildOptions());
		TestTrue(What, Unknown(Result) && Result.Diagnostics.Num() == 1
			&& Result.Diagnostics[0].Severity == EHotUpdateDiagnosticSeverity::Warning
			&& Result.Snapshot.MakeStableSequence() == Plain.Snapshot.MakeStableSequence()
			&& Result.FileManifestHash == Before.Hash && Result.Manifest && Stamp.Unchanged(Run.Extension));
	};
	Fallback(TEXT("Truncated extension"), Text.LeftChop(3));
	Fallback(TEXT("Unsupported schema"), Text.Replace(TEXT("\"schemaVersion\":1"), TEXT("\"schemaVersion\":2")));
	Fallback(TEXT("Wrong schema type"), Text.Replace(TEXT("\"schemaVersion\":1"), TEXT("\"schemaVersion\":\"1\"")));
	Fallback(TEXT("Duplicate field"), Text.Replace(TEXT("\"schemaVersion\":1"), TEXT("\"schemaVersion\":2,\"schemaVersion\":1")));
	Fallback(TEXT("Wrong version"), Text.Replace(TEXT("1.0.0"), TEXT("1.0.1")));
	Fallback(TEXT("Wrong platform"), Text.Replace(TEXT("Windows"), TEXT("Linux")));
	Fallback(TEXT("Wrong asset format"), Text.Replace(TEXT("\"pak\""), TEXT("\"iostore\"")));
	Fallback(TEXT("Invalid texture format"), Text.Replace(TEXT("\"textureFormat\":1"), TEXT("\"textureFormat\":999")));
	Fallback(TEXT("Missing scope"), Text.Replace(TEXT("\"scopeDigest\""), TEXT("\"notScope\"")));
	Fallback(TEXT("Stale source size"), Text.Replace(TEXT("\"sourceBytes\":3"), TEXT("\"sourceBytes\":4")));
	Fallback(TEXT("Incomplete dependencies"), Text.Replace(TEXT("\"dependenciesComplete\":true"), TEXT("\"dependenciesComplete\":false")));
	Fallback(TEXT("Bad origin"), Text.Replace(TEXT("\"origin\":1"), TEXT("\"origin\":-1")));
	Fallback(TEXT("Traversal node collides"), Text.Replace(TEXT("/Game/External"), TEXT("/Game/Map")));
	Fallback(TEXT("Invalid edge endpoint"), Text.Replace(TEXT("\"target\":\"/Game/Body\""), TEXT("\"target\":\"C:/Secret\"")));
	Fallback(TEXT("Invalid relation"), Text.Replace(TEXT("\"relation\":1"), TEXT("\"relation\":2")));
	Fallback(TEXT("Missing edge source"), Text.Replace(TEXT("\"source\":\"/Game/Map\""), TEXT("\"source\":\"/Game/Missing\"")));
	Fallback(TEXT("Changed but well-formed edges"), Text.Replace(TEXT("\"relation\":1"), TEXT("\"relation\":0")));
	Fallback(TEXT("Invalid class path"), Text.Replace(TEXT("/Script/Engine.World"), TEXT("/home/user/private")));
	TestTrue(TEXT("All fallbacks were read only"), Before.Unchanged(Run.Main));
	TestTrue(TEXT("Identical text without the original BOM invalidates the binding"), Save(Run.Extension, Text)
		&& Save(Run.Main, Base) && Before.Hash != FStamp(Run.Main).Hash && Unknown(FReader::Read(Run.Main, BuildOptions())));
	TestTrue(TEXT("A valid extension cannot rescue a broken main file"),
		Save(Run.Main, TEXT("{")) && Failed(FReader::Read(Run.Main, BuildOptions())));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateExtensionWriteGuardsTest, "HotUpdate.Core.Snapshot.ExtensionWriteGuards",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateExtensionWriteGuardsTest::RunTest(const FString& Parameters)
{
	using namespace HotUpdateSnapshotReaderTests;
	FFixture Run;
	if (!TestTrue(TEXT("Fresh test directory"), Run.Create()))
	{
		return false;
	}
	const FStamp Before(Run.Main);
	const auto Original = Run.Scan();
	if (!TestTrue(TEXT("Valid source inputs"), Original.IsComplete() && Original.Entries.Num() == 3))
	{
		return false;
	}
	FString Error;
	TestTrue(TEXT("No unspecified or unprepared run"), !FReader::WriteTestExtension(FGuid(), Original, Error)
		&& !FReader::WriteTestExtension(FGuid::NewGuid(), Original, Error));
	const auto Reject = [&](const TCHAR* What, auto Change)
	{
		auto Bad = Original;
		Change(Bad);
		TestTrue(What, !FReader::WriteTestExtension(Run.Id, Bad, Error) && !Error.IsEmpty()
			&& !Error.Contains(TEXT("DO_NOT_PERSIST")) && !IFileManager::Get().FileExists(*Run.Extension));
	};
	Reject(TEXT("Legacy history cannot be fabricated"), [](auto& S) { S.Entries[0].bSelectionKnown = false; });
	Reject(TEXT("Incomplete collection"), [](auto& S) { S.Status = EHotUpdateInputStatus::Cancelled; });
	Reject(TEXT("Invalid scope"), [](auto& S) { S.ScopeDigest = TEXT("not a digest"); });
	Reject(TEXT("Changed source"), [](auto& S) { ++S.Entries[0].SourceBytes; });
	Reject(TEXT("Unrelated format"), [](auto& S) { S.AssetFormat = EHotUpdateBuildContainerMode::IoStore; });
	Reject(TEXT("Missing source record"), [](auto& S) { S.Entries.Pop(); });
	Reject(TEXT("Local class path"), [](auto& S) { S.Entries[1].ClassPath = TEXT("X:/DO_NOT_PERSIST"); });
	Reject(TEXT("Local root rule"), [](auto& S) { S.Entries[1].SelectionReasons[0].Rule = TEXT("/home/DO_NOT_PERSIST"); });
	Reject(TEXT("Unsafe exclusion"), [](auto& S) { S.Exclusions[0].Rule = TEXT("D:/DO_NOT_PERSIST"); });
	Reject(TEXT("UFS cannot produce edges"), [](auto& S) { S.Entries[2].DirectDependencies.Add({ TEXT("/Game/Map") }); });
	Reject(TEXT("Duplicate direct edge"), [](auto& S) { S.Entries[0].DirectDependencies.Add({ TEXT("/Game/Map") }); });
	TestTrue(TEXT("No accidental output"), Before.Unchanged(Run.Main)
		&& !IFileManager::Get().DirectoryExists(*FPaths::GetPath(Run.Extension)));
	return true;
}

#endif
