// Copyright czm. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS

#include "HotUpdateVersionManager.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformFile.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/ScopedTemporaryDirectory.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateRegistryManagerTest, "HotUpdate.Editor.VersionManagement.RegistryReadBack",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateRegistryManagerTest::RunTest(const FString& Parameters)
{
	UE::FScopedTemporaryDirectory Temp;
	if (!TestTrue(TEXT("Isolated registry"), Temp.IsValid())) return false;
	const FString Saved = FPaths::ConvertRelativePathToFull(Temp.GetPath()) / TEXT("Saved");
	const FString Path = Saved / TEXT("HotUpdateBuild/VersionRegistry.json");
	FHotUpdateVersionManager First(Saved), Second(Saved);
	FHotUpdateEditorVersionInfo Row;
	Row.VersionString = TEXT("2.0.0");
	Row.CreatedTime = FDateTime::UtcNow();
	Row.FileManifestPath = Saved / TEXT("windows/filemanifest.json");
	TestFalse(TEXT("Initial cache in second manager"), Second.VersionExists(Row.VersionString, Row.Platform));
	if (!TestTrue(TEXT("Register Windows"), First.RegisterVersion(Row))) return false;
	const auto Windows = Row;
	Row.Platform = EHotUpdatePlatform::Linux;
	Row.FileManifestPath = Saved / TEXT("linux/filemanifest.json");
	TestTrue(TEXT("Re-read before write even if already loaded"), Second.RegisterVersion(Row)
		&& Second.GetVersionInfo(Row.VersionString, Windows.Platform).FileManifestPath == Windows.FileManifestPath);
	AddExpectedMessagePlain(TEXT("[TargetExists]"), ELogVerbosity::Warning);
	TestTrue(TEXT("No replacement on duplicate"), !First.RegisterVersion(Row)
		&& First.VersionExists(Row.VersionString, Row.Platform));
	FString Before, After;
	if (!TestTrue(TEXT("Read old table"), FFileHelper::LoadFileToString(Before, *Path))) return false;
	auto New = Windows;
	New.VersionString = TEXT("2.0.1");
	New.PackageKind = EHotUpdatePackageKind::Patch;
	New.BaseVersion = Windows.VersionString;
	New.FileManifestPath = Saved / TEXT("patch/filemanifest.json");
#if PLATFORM_WINDOWS
	{
		// Keep the old file readable but deny replacement. This is a real I/O error, not an injected bool.
		TUniquePtr<IFileHandle> Hold(IPlatformFile::GetPlatformPhysical().OpenRead(*Path));
		if (!TestTrue(TEXT("Held open for read"), Hold.IsValid())) return false;
		AddExpectedMessagePlain(TEXT("[RegistryReplaceFailed]"), ELogVerbosity::Warning,
			EAutomationExpectedMessageFlags::Contains, 2);
		TestFalse(TEXT("Failed registration"), First.RegisterVersion(New));
		TestFalse(TEXT("No optimistic memory record"), First.VersionExists(New.VersionString, New.Platform));
		TestFalse(TEXT("Failed unregistration"), First.UnregisterVersion(Windows.VersionString, Windows.Platform));
		TestTrue(TEXT("Old view and original bytes survive failed saves"),
			First.VersionExists(Row.VersionString, Row.Platform)
			&& First.VersionExists(Windows.VersionString, Windows.Platform)
			&& FFileHelper::LoadFileToString(After, *Path) && Before == After);
	}
#endif
	TestTrue(TEXT("Retry without re-opening manager"), First.RegisterVersion(New));
	Second.ReloadRegistry();
	TestTrue(TEXT("Direct baseline retained"),
		Second.GetVersionInfo(New.VersionString, New.Platform).BaseVersion == Windows.VersionString);
	TestTrue(TEXT("Removing only Linux retains both Windows versions"),
		Second.UnregisterVersion(Row.VersionString, Row.Platform) && !Second.VersionExists(Row.VersionString, Row.Platform)
		&& Second.GetVersionHistory(Windows.Platform).Num() == 2);
	TestFalse(TEXT("No successful removal for a missing platform"), Second.UnregisterVersion(Row.VersionString, Row.Platform));
	return true;
}

#endif
