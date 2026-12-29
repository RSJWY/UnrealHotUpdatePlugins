// Copyright czm. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS

#include "Core/HotUpdateFileUtils.h"
#include "Core/HotUpdateManager.h"
#include "Download/HotUpdateHttpDownloader.h"
#include "Misc/AutomationTest.h"

namespace HotUpdateContainerTests
{
	FHotUpdateFileInfo MakeFile(const TCHAR* Path, const int64 Size, const TCHAR* Hash)
	{
		FHotUpdateFileInfo File;
		File.Path = Path;
		File.Size = Size;
		File.Hash = Hash;
		return File;
	}

	FHotUpdateContainerInfo MakeIoStoreContainer()
	{
		FHotUpdateContainerInfo Container;
		Container.ContainerName = TEXT("Patch_1.0.1_P");
		Container.ContainerType = EHotUpdateContainerType::Patch;
		Container.Version = TEXT("1.0.1");
		Container.UtocFile = MakeFile(TEXT("Paks/Patch_1.0.1_P.utoc"), 11, TEXT("utoc-hash"));
		Container.UcasFile = MakeFile(TEXT("Paks/Patch_1.0.1_P.ucas"), 22, TEXT("ucas-hash"));
		Container.PakFile = MakeFile(TEXT("Paks/Patch_1.0.1_P.pak"), 33, TEXT("pak-hash"));
		Container.AdditionalFiles = {
			MakeFile(TEXT("Paks/Patch_1.0.1_P.sig"), 44, TEXT("sig-hash")),
			MakeFile(TEXT("Paks/Patch_1.0.1_P_s1.ucas"), 55, TEXT("partition-hash"))
		};
		return Container;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateManifestContainerFilesTest, "HotUpdate.Manifest.ContainerFiles",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateManifestContainerFilesTest::RunTest(const FString& Parameters)
{
	using namespace HotUpdateContainerTests;

	FHotUpdateManifest Manifest;
	const FHotUpdateContainerInfo IoStoreContainer = MakeIoStoreContainer();
	Manifest.Containers.Add(IoStoreContainer);

	FHotUpdateContainerInfo PakContainer;
	PakContainer.ContainerName = TEXT("LegacyPatch");
	PakContainer.ContainerType = EHotUpdateContainerType::Patch;
	PakContainer.Version = TEXT("1.0.0");
	PakContainer.PakFile = MakeFile(TEXT("Paks/LegacyPatch.pak"), 66, TEXT("legacy-pak-hash"));
	Manifest.Containers.Add(PakContainer);

	TestEqual(TEXT("Container size includes additional files"), IoStoreContainer.GetTotalSize(), 165LL);

	FHotUpdateManifest Parsed;
	const FString Json = UHotUpdateFileUtils::ManifestToJsonString(Manifest);
	if (!TestTrue(TEXT("Manifest parses"), UHotUpdateFileUtils::ParseManifestFromJson(Json, Parsed))
		|| !TestEqual(TEXT("Both containers round-trip"), Parsed.Containers.Num(), 2))
	{
		return false;
	}

	const FHotUpdateContainerInfo& ParsedIoStore = Parsed.Containers[0];
	TestEqual(TEXT("Container name"), ParsedIoStore.ContainerName, IoStoreContainer.ContainerName);
	TestEqual(TEXT("Container version"), ParsedIoStore.Version, IoStoreContainer.Version);
	TestTrue(TEXT("Container type"), ParsedIoStore.ContainerType == EHotUpdateContainerType::Patch);
	TestTrue(TEXT("Utoc file"), ParsedIoStore.UtocFile == IoStoreContainer.UtocFile);
	TestTrue(TEXT("Ucas file"), ParsedIoStore.UcasFile == IoStoreContainer.UcasFile);
	TestTrue(TEXT("Pak file"), ParsedIoStore.PakFile == IoStoreContainer.PakFile);
	if (TestEqual(TEXT("Additional file count"), ParsedIoStore.AdditionalFiles.Num(), 2))
	{
		for (int32 Index = 0; Index < IoStoreContainer.AdditionalFiles.Num(); ++Index)
		{
			TestTrue(*FString::Printf(TEXT("Additional file %d"), Index),
				ParsedIoStore.AdditionalFiles[Index] == IoStoreContainer.AdditionalFiles[Index]);
		}
	}
	TestEqual(TEXT("Round-tripped container size"), ParsedIoStore.GetTotalSize(), 165LL);

	const FHotUpdateContainerInfo& ParsedPak = Parsed.Containers[1];
	TestTrue(TEXT("Legacy Pak file"), ParsedPak.PakFile == PakContainer.PakFile);
	TestTrue(TEXT("Legacy Pak has no Utoc"), ParsedPak.UtocFile.Path.IsEmpty());
	TestTrue(TEXT("Legacy Pak has no Ucas"), ParsedPak.UcasFile.Path.IsEmpty());
	TestEqual(TEXT("Legacy Pak has no additional files"), ParsedPak.AdditionalFiles.Num(), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateManifestAdditionalFileValidationTest, "HotUpdate.Manifest.AdditionalFileValidation",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateManifestAdditionalFileValidationTest::RunTest(const FString& Parameters)
{
	const TArray<FString> InvalidManifests = {
		TEXT(R"({"containers":[{"additionalFiles":[{"size":1,"hash":"hash"}]}]})"),
		TEXT(R"({"containers":[{"additionalFiles":[{"path":"","size":1,"hash":"hash"}]}]})"),
		TEXT(R"({"containers":[{"additionalFiles":[{"path":"Paks/Patch.sig","hash":"hash"}]}]})"),
		TEXT(R"({"containers":[{"additionalFiles":[{"path":"Paks/Patch.sig","size":0,"hash":"hash"}]}]})"),
		TEXT(R"({"containers":[{"additionalFiles":[{"path":"Paks/Patch.sig","size":1}]}]})"),
		TEXT(R"({"containers":[{"additionalFiles":[{"path":"Paks/Patch.sig","size":1,"hash":""}]}]})")
	};

	for (int32 Index = 0; Index < InvalidManifests.Num(); ++Index)
	{
		AddExpectedError(TEXT("Invalid additional container file"), EAutomationExpectedErrorFlags::Contains, 1);
		FHotUpdateManifest Manifest;
		TestFalse(*FString::Printf(TEXT("Invalid additional file %d is rejected"), Index),
			UHotUpdateFileUtils::ParseManifestFromJson(InvalidManifests[Index], Manifest));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateManifestDownloadTasksTest, "HotUpdate.Download.ManifestContainerFiles",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateManifestDownloadTasksTest::RunTest(const FString& Parameters)
{
	using namespace HotUpdateContainerTests;

	UHotUpdateHttpDownloader* Downloader = NewObject<UHotUpdateHttpDownloader>(GetTransientPackage());
	Downloader->Initialize(0);
	const TArray<FHotUpdateContainerInfo> Containers = { MakeIoStoreContainer() };
	Downloader->AddManifestDownloadTasks(Containers, TEXT("http://localhost/1.0.1/Windows"),
		TEXT("1.0.1"), FPaths::ProjectSavedDir() / TEXT("HotUpdateTests/1.0.1"));
	Downloader->StartDownload();

	const FHotUpdateProgress Progress = Downloader->GetProgress();
	TestEqual(TEXT("All container files become download tasks"), Progress.TotalFiles, 5);
	TestEqual(TEXT("Download size includes additional files"), Progress.TotalBytes, 165LL);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateIncrementalDownloadTest, "HotUpdate.Update.IncrementalContainers",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateIncrementalDownloadTest::RunTest(const FString& Parameters)
{
	using namespace HotUpdateContainerTests;

	UGameInstance* GameInstance = NewObject<UGameInstance>(GetTransientPackage());
	UHotUpdateManager* Manager = NewObject<UHotUpdateManager>(GameInstance);
	FHotUpdateManifest ServerManifest;
	ServerManifest.Containers.Add(MakeIoStoreContainer());
	const FHotUpdateManifest LocalManifest = ServerManifest;

	FHotUpdateVersionCheckResult Result;
	Manager->CalculateIncrementalDownload(ServerManifest, LocalManifest, Result);
	TestEqual(TEXT("Unchanged container is skipped"), Result.SkippedContainerCount, 1);
	TestEqual(TEXT("Unchanged container is not downloaded"), Result.UpdateContainers.Num(), 0);
	TestEqual(TEXT("Unchanged download size"), Result.IncrementalDownloadSize, 0LL);
	TestEqual(TEXT("Skipped size includes additional files"), Result.SkippedTotalSize, 165LL);

	FHotUpdateManifest ChangedManifest = ServerManifest;
	ChangedManifest.Containers[0].AdditionalFiles[0].Hash = TEXT("changed-sig-hash");
	Result = FHotUpdateVersionCheckResult();
	Manager->CalculateIncrementalDownload(ChangedManifest, LocalManifest, Result);
	TestEqual(TEXT("Changed additional file hash modifies container"), Result.ModifiedContainerCount, 1);
	TestEqual(TEXT("Changed container is downloaded"), Result.UpdateContainers.Num(), 1);
	TestEqual(TEXT("Changed download size includes additional files"), Result.IncrementalDownloadSize, 165LL);

	ChangedManifest = ServerManifest;
	ChangedManifest.Containers[0].AdditionalFiles.Swap(0, 1);
	Result = FHotUpdateVersionCheckResult();
	Manager->CalculateIncrementalDownload(ChangedManifest, LocalManifest, Result);
	TestEqual(TEXT("Additional file order does not modify container"), Result.ModifiedContainerCount, 0);
	TestEqual(TEXT("Reordered additional files are skipped"), Result.SkippedContainerCount, 1);
	TestEqual(TEXT("Reordered additional files do not require download"), Result.UpdateContainers.Num(), 0);

	ChangedManifest = ServerManifest;
	ChangedManifest.Containers[0].AdditionalFiles.RemoveAt(1);
	Result = FHotUpdateVersionCheckResult();
	Manager->CalculateIncrementalDownload(ChangedManifest, LocalManifest, Result);
	TestEqual(TEXT("Removed additional file modifies container"), Result.ModifiedContainerCount, 1);

	ChangedManifest = ServerManifest;
	ChangedManifest.Containers[0].AdditionalFiles.Add(MakeFile(TEXT("Paks/Patch_1.0.1_P_s2.ucas"), 77, TEXT("partition-2-hash")));
	Result = FHotUpdateVersionCheckResult();
	Manager->CalculateIncrementalDownload(ChangedManifest, LocalManifest, Result);
	TestEqual(TEXT("Added additional file modifies container"), Result.ModifiedContainerCount, 1);
	TestEqual(TEXT("Added partition contributes to download size"), Result.IncrementalDownloadSize, 242LL);
	return true;
}

#endif
