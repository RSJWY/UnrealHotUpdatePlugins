// Copyright czm. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS

#include "Paths/HotUpdateBuildPaths.h"
#include "HAL/FileManager.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/ScopedTemporaryDirectory.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateReadOnlyLookupTest, "HotUpdate.Core.Paths.ReadOnlyLookup",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateReadOnlyLookupTest::RunTest(const FString& Parameters)
{
	using EPlatform = EHotUpdateBuildPlatform;
	using ETexture = EHotUpdateBuildTextureFormat;

	UE::FScopedTemporaryDirectory Temp;
	if (!TestTrue(TEXT("Create isolated fixture"), Temp.IsValid()))
	{
		return false;
	}
	const FString Saved = Temp.GetPath() / TEXT("Saved");
	const FString Custom = Temp.GetPath() / TEXT("User Output");
	const FString Version = TEXT("1.2.3");
	const FHotUpdateBuildPaths Paths(Saved);
	const auto WriteFixture = [this](const FString& Filename, const FString& Contents)
	{
		return TestTrue(TEXT("Write fixture: ") + Filename,
			IFileManager::Get().MakeDirectory(*FPaths::GetPath(Filename), true)
			&& FFileHelper::SaveStringToFile(Contents, *Filename, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM));
	};

	TestEqualSensitive(TEXT("Default version directory"), Paths.GetVersionDir(Version, EPlatform::Windows),
		Saved / TEXT("HotUpdateBuild/Versions/1.2.3/Windows"));
	TestTrue(TEXT("No manifest"), Paths.FindBaseFileManifest(Version, EPlatform::Windows).IsEmpty());
	TestFalse(TEXT("No Saved created by lookup"), FPaths::DirectoryExists(Saved));

	const FString Registry = Saved / TEXT("HotUpdateVersions/VersionRegistry.json");
	const FString Original = TEXT("{ \"versions\": [] }");
	if (!WriteFixture(Registry, Original))
	{
		return false;
	}

	// 逆优先级逐个加入同名文件，每一步都保留低优先级候选。
	const FString Candidates[] = {
		Saved / TEXT("BaseVersionBuilds/1.2.3/Windows/filemanifest.json"),
		Saved / TEXT("HotUpdateBuild/Base/1.2.3/Windows/filemanifest.json"),
		Saved / TEXT("HotUpdateVersions/1.2.3/Windows/filemanifest.json"),
		Saved / TEXT("HotUpdateBuild/Versions/1.2.3/Windows/filemanifest.json"),
	};
	for (const FString& Candidate : Candidates)
	{
		if (!WriteFixture(Candidate, TEXT("{}")))
		{
			return false;
		}
		TestEqualSensitive(TEXT("Lookup precedence"), Paths.FindBaseFileManifest(Version, EPlatform::Windows), Candidate);
	}

	const FString Android = Saved / TEXT("HotUpdateBuild/Versions/1.2.3/Android/filemanifest.json");
	const FString ASTC = Saved / TEXT("HotUpdateVersions/1.2.3/Android_ASTC/filemanifest.json");
	if (!WriteFixture(Android, TEXT("{}")) || !WriteFixture(ASTC, TEXT("{}")))
	{
		return false;
	}
	TestEqualSensitive(TEXT("Same version, Android"), Paths.FindBaseFileManifest(Version, EPlatform::Android), Android);
	TestEqualSensitive(TEXT("Exact texture, legacy"), Paths.FindBaseFileManifest(Version, EPlatform::Android, ETexture::ASTC), ASTC);
	TestTrue(TEXT("No texture fallback"), Paths.FindBaseFileManifest(Version, EPlatform::Android, ETexture::DXT).IsEmpty());
	TestTrue(TEXT("No platform fallback"), Paths.FindBaseFileManifest(Version, EPlatform::Linux).IsEmpty());
	TestTrue(TEXT("No version fallback"), Paths.FindBaseFileManifest(TEXT("1.2.4"), EPlatform::Windows).IsEmpty());

	const FString CustomDir = Custom / TEXT("1.2.3/Android_ASTC");
	TestEqualSensitive(TEXT("Explicit version root"), Paths.GetVersionDir(Version, EPlatform::Android, ETexture::ASTC, Custom), CustomDir);
	TestTrue(TEXT("Missing explicit root does not select a different baseline"),
		Paths.FindBaseFileManifest(Version, EPlatform::Android, ETexture::ASTC, Custom).IsEmpty());
	TestFalse(TEXT("No user directory created"), FPaths::DirectoryExists(Custom));
	const FString CustomFile = CustomDir / TEXT("filemanifest.json");
	if (!WriteFixture(CustomFile, TEXT("{}")))
	{
		return false;
	}
	TestEqualSensitive(TEXT("Explicit root wins"), Paths.FindBaseFileManifest(Version, EPlatform::Android, ETexture::ASTC, Custom), CustomFile);
	TestEqualSensitive(TEXT("No remembered override"), Paths.FindBaseFileManifest(Version, EPlatform::Android, ETexture::ASTC), ASTC);
	TestTrue(TEXT("Version cannot leave the explicit root"), Paths.FindBaseFileManifest(
		TEXT("../Saved/HotUpdateBuild/Versions/1.2.3"), EPlatform::Windows, ETexture::Multi, Custom).IsEmpty());
	TestTrue(TEXT("No directory for an empty version"), Paths.GetVersionDir(TEXT(""), EPlatform::Windows).IsEmpty());

	FString After;
	TestTrue(TEXT("Legacy registry still exists"), FFileHelper::LoadFileToString(After, *Registry));
	TestEqualSensitive(TEXT("Legacy registry unchanged"), After, Original);
	TestFalse(TEXT("No registry migration"), FPaths::FileExists(Saved / TEXT("HotUpdateBuild/VersionRegistry.json")));
	TestFalse(TEXT("No registry under Versions"), FPaths::FileExists(Saved / TEXT("HotUpdateBuild/Versions/VersionRegistry.json")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateLegacyRemapTest, "HotUpdate.Core.Paths.LegacyRemap",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateLegacyRemapTest::RunTest(const FString& Parameters)
{
	const FString Saved = TEXT("Project/Saved");
	const FHotUpdateBuildPaths Paths(Saved);
	TestEqualSensitive(TEXT("Case and slashes"), Paths.RemapLegacyBuildPath(TEXT("Project\\Saved\\hotupdateversions\\v\\Windows\\filemanifest.json")),
		Saved / TEXT("HotUpdateBuild/Versions/v/Windows/filemanifest.json"));
	TestEqualSensitive(TEXT("Base"), Paths.RemapLegacyBuildPath(Saved / TEXT("BaseVersionBuilds/v")), Saved / TEXT("HotUpdateBuild/Base/v"));
	TestEqualSensitive(TEXT("Custom"), Paths.RemapLegacyBuildPath(Saved / TEXT("HotUpdateCustomPackages/v")), Saved / TEXT("HotUpdateBuild/CustomPackages/v"));
	const FString Unchanged[] = {
		FString(), Saved / TEXT("HotUpdateVersions"), Saved / TEXT("HotUpdateVersionsBackup/v"),
		Saved / TEXT("BaseVersionBuilds2/v"), Saved / TEXT("HotUpdateCustomPackages-Old/v"),
		Saved / TEXT("Other/HotUpdateVersions/v"), TEXT("User\\HotUpdateVersions\\v"),
	};
	for (const FString& Path : Unchanged)
	{
		TestEqualSensitive(TEXT("Unmatched path stays verbatim"), Paths.RemapLegacyBuildPath(Path), Path);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateInvalidPathTargetTest, "HotUpdate.Core.Paths.InvalidTarget",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateInvalidPathTargetTest::RunTest(const FString& Parameters)
{
	const FHotUpdateBuildPaths Paths(TEXT("Project/Saved"));
	AddExpectedMessagePlain(TEXT("Unknown HotUpdate platform: 256"), ELogVerbosity::Error);
	TestTrue(TEXT("No Windows fallback"), Paths.GetVersionDir(TEXT("1"), static_cast<EHotUpdateBuildPlatform>(256)).IsEmpty());
	AddExpectedMessagePlain(TEXT("Unknown HotUpdate Android texture format: -1"), ELogVerbosity::Error);
	TestTrue(TEXT("No Multi fallback"), Paths.GetCookedPlatformDir(EHotUpdateBuildPlatform::Android,
		static_cast<EHotUpdateBuildTextureFormat>(-1)).IsEmpty());
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
