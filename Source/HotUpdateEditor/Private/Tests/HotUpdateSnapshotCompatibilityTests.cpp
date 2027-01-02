// Copyright czm. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS

#include "HotUpdateDiffTool.h"
#include "HotUpdatePatchPackageBuilder.h"
#include "HAL/FileManager.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "Misc/Guid.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateSnapshotCompatibilityTest, "HotUpdate.Editor.Snapshot.ReadOnlyBaseline",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateSnapshotCompatibilityTest::RunTest(const FString& Parameters)
{
	IFileManager& Files = IFileManager::Get();
	const FString Dir = FPaths::AutomationTransientDir() / FGuid::NewGuid().ToString(EGuidFormats::Digits);
	if (!TestTrue(TEXT("Fresh fixture directory"), !Files.DirectoryExists(*Dir) && Files.MakeDirectory(*Dir, true)))
	{
		return false;
	}
	const FString Original = Dir / TEXT("legacy.json");
	const FString Current = Dir / TEXT("filemanifest.json");
	const FString Duplicate = Dir / TEXT("duplicate.json");
	ON_SCOPE_EXIT
	{
		Files.Delete(*Original);
		Files.Delete(*Current);
		Files.Delete(*Duplicate);
		Files.DeleteDirectory(*Dir);
	};

	const FString Legacy = TEXT(R"({
		"versionInfo":{"versionString":"1.0.0"},
		"assets":[{"path":"/Game/Hero","size":16,"hash":"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"}]
	})");
	const FString FileManifest = TEXT(R"({
		"version":{"version":"1.0.1","platform":"Windows","assetFormat":"pak"},
		"baseVersion":"1.0.1","containers":[],
		"files":[
			{"filePath":"/Game/Hero","fileSize":19,"fileHash":"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb","chunkId":7},
			{"filePath":"/Game/UI/tuning.cn.json","fileSize":0,"fileHash":"da39a3ee5e6b4b0d3255bfef95601890afd80709"}
		]
	})");
	const FString Conflict = FileManifest.Replace(TEXT("/Game/UI/tuning.cn.json"), TEXT("/Game/Hero"));
	if (!TestTrue(TEXT("Write only in this test run"), FFileHelper::SaveStringToFile(Legacy, *Original)
		&& FFileHelper::SaveStringToFile(FileManifest, *Current) && FFileHelper::SaveStringToFile(Conflict, *Duplicate)))
	{
		return false;
	}
	const FDateTime OriginalTime = Files.GetTimeStamp(*Original);
	const FDateTime CurrentTime = Files.GetTimeStamp(*Current);
	const auto Report = FHotUpdateDiffTool().CompareManifests(Original, Current);
	TestTrue(TEXT("Old assets and current files remain comparable"), Report.BaseVersion == TEXT("1.0.0")
		&& Report.TargetVersion == TEXT("1.0.1") && Report.DeletedAssets.IsEmpty()
		&& Report.ModifiedAssets.Num() == 1 && Report.ModifiedAssets[0].AssetPath == TEXT("/Game/Hero")
		&& Report.ModifiedAssets[0].OldSize == 16 && Report.ModifiedAssets[0].NewSize == 19
		&& Report.AddedAssets.Num() == 1 && Report.AddedAssets[0].AssetPath == TEXT("/Game/UI/tuning.cn.json")
		&& Report.AddedAssets[0].NewSize == 0);

	FHotUpdatePatchPackageConfig Config;
	Config.PatchVersion = TEXT("1.0.2");
	Config.BaseVersion = TEXT("1.0.1");
	Config.Platform = EHotUpdatePlatform::Windows;
	Config.BaseFileManifestPath.FilePath = Current;
	FString Error;
	TestTrue(TEXT("Pre-kind base with a real empty container array"), FHotUpdatePatchPackageBuilder::ValidateConfig(Config, Error));
	const auto ExpectRejected = [&](const TCHAR* Why)
	{
		Error.Reset();
		TestTrue(Why, !FHotUpdatePatchPackageBuilder::ValidateConfig(Config, Error) && !Error.IsEmpty());
	};
	Config.Platform = EHotUpdatePlatform::Linux;
	ExpectRejected(TEXT("Wrong platform blocked before Cook"));
	Config.Platform = EHotUpdatePlatform::Windows;
	Config.BaseFileManifestPath.FilePath = Duplicate;
	ExpectRejected(TEXT("A conflicting source cannot overwrite the first entry"));
	Config.BaseFileManifestPath.FilePath = Current;
	Config.BaseVersion = TEXT("1.0.0");
	ExpectRejected(TEXT("The requested parent must match the manifest"));
	Config.BaseFileManifestPath.FilePath = Original;
	ExpectRejected(TEXT("Compare-only input is not a build baseline"));

	FString A, B;
	TestTrue(TEXT("Reads do not save or backfill history"), Files.GetTimeStamp(*Original) == OriginalTime
		&& Files.GetTimeStamp(*Current) == CurrentTime && !Files.DirectoryExists(*(Dir / TEXT("BuildInfo")))
		&& FFileHelper::LoadFileToString(A, *Original) && A == Legacy
		&& FFileHelper::LoadFileToString(B, *Current) && B == FileManifest);
	return true;
}

#endif
