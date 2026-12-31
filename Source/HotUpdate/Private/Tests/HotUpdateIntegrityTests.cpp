// Copyright czm. All Rights Reserved.
#if WITH_DEV_AUTOMATION_TESTS
#include "Core/HotUpdateIntegrity.h"
#include "Core/HotUpdateVersionStorage.h"
#include "Core/HotUpdateFileUtils.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "HAL/FileManager.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateIntegrityTest, "HotUpdate.Integrity.CompleteInstallation",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateIntegrityTest::RunTest(const FString& Parameters)
{
	const FString Root = FPaths::ProjectSavedDir() / TEXT("HotUpdateTests") / FGuid::NewGuid().ToString(EGuidFormats::Digits);
	FHotUpdateManifest Manifest;
	Manifest.VersionInfo = FHotUpdateVersionInfo::FromString(TEXT("1.0.2"));
	Manifest.VersionInfo.Platform = TEXT("Windows");
	Manifest.BaseVersion = TEXT("1.0.0");
	FHotUpdateVersionInfo Base = FHotUpdateVersionInfo::FromString(Manifest.BaseVersion);
	Base.Platform = TEXT("Windows");
	FHotUpdateContainerInfo Container;
	Container.ContainerName = TEXT("required");
	Container.OriginVersion = TEXT("1.0.1"); // unchanged container from a previous release
	auto MakeFile = [&](const TCHAR* Name)
	{
		FHotUpdateFileInfo File;
		File.Path = FString(TEXT("Paks/required.")) + Name;
		const FString Path = Root / Container.OriginVersion / File.Path;
		IFileManager::Get().MakeDirectory(*FPaths::GetPath(Path), true);
		FFileHelper::SaveStringToFile(TEXT("abcd"), *Path, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
		File.Size = IFileManager::Get().FileSize(*Path);
		File.Hash = UHotUpdateFileUtils::CalculateFileHash(Path);
		return File;
	};
	Container.PakFile = MakeFile(TEXT("pak"));
	Container.UtocFile = MakeFile(TEXT("utoc"));
	Container.UcasFile = MakeFile(TEXT("ucas"));
	Container.AdditionalFiles.Add(MakeFile(TEXT("sig")));
	Manifest.Containers.Add(Container);
	FString Error;
	TestTrue(TEXT("Complete compatible minimal package"), HotUpdateIntegrity::ValidateManifest(Manifest, Base, {TEXT("required")}, true, Error));
	int32 Done = 0, Total = 0;
	TestTrue(TEXT("Cross-version complete set verifies"), HotUpdateIntegrity::VerifyManifest(Manifest, Root, Error,
		[&](int32 D, int32 T) { Done = D; Total = T; }));
	TestEqual(TEXT("All required files counted"), Total, 4);
	TestEqual(TEXT("All required files verified"), Done, Total);
	for (const FHotUpdateFileInfo& File : HotUpdateIntegrity::GetFiles(Container))
	{
		const FString Path = Root / Container.OriginVersion / File.Path;
		FFileHelper::SaveStringToFile(TEXT("dcba"), *Path, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
		TestFalse(TEXT("Same-size corruption blocks the whole set"), HotUpdateIntegrity::VerifyManifest(Manifest, Root, Error));
		FFileHelper::SaveStringToFile(TEXT("abcd"), *Path, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
		IFileManager::Get().Delete(*Path);
		TestFalse(TEXT("Missing Pak/Utoc/Ucas/sidecar blocks set"), HotUpdateIntegrity::VerifyManifest(Manifest, Root, Error));
		FFileHelper::SaveStringToFile(TEXT("abcd"), *Path, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
	}
	TestFalse(TEXT("Missing required container"), HotUpdateIntegrity::ValidateManifest(Manifest, Base, {TEXT("other")}, true, Error));
	TestFalse(TEXT("Unknown minimal-package completion set"), HotUpdateIntegrity::ValidateManifest(Manifest, Base, {}, true, Error));
	FHotUpdateManifest Invalid = Manifest;
	Invalid.Containers.Empty();
	TestFalse(TEXT("Empty manifest cannot complete minimal package"), HotUpdateIntegrity::ValidateManifest(Invalid, Base, {TEXT("required")}, true, Error));
	Invalid = Manifest;
	Invalid.Containers[0].UtocFile = FHotUpdateFileInfo();
	Invalid.Containers[0].UcasFile = FHotUpdateFileInfo();
	TMap<FString, TArray<FString>> RequiredFiles;
	RequiredFiles.Add(TEXT("required"), { Container.PakFile.Path, Container.UtocFile.Path, Container.UcasFile.Path });
	TestFalse(TEXT("Dropping both IoStore declarations cannot masquerade as a complete Pak"),
		HotUpdateIntegrity::ValidateManifest(Invalid, Base, {TEXT("required")}, true, Error, &RequiredFiles));
	Invalid = Manifest;
	Invalid.BaseVersion = TEXT("2.0.0");
	TestFalse(TEXT("Different base program blocked"), HotUpdateIntegrity::ValidateManifest(Invalid, Base, {}, false, Error));
	Invalid = Manifest;
	Invalid.VersionInfo.Platform = TEXT("Android");
	TestFalse(TEXT("Wrong platform blocked"), HotUpdateIntegrity::ValidateManifest(Invalid, Base, {}, false, Error));
	Invalid = Manifest;
	Invalid.Containers[0].OriginVersion = TEXT("../outside");
	TestFalse(TEXT("Container directory escape blocked"), HotUpdateIntegrity::ValidateManifest(Invalid, Base, {}, false, Error));
	Invalid = Manifest;
	Invalid.Containers[0].PakFile.Path = TEXT("../outside.pak");
	TestFalse(TEXT("File path escape blocked"), HotUpdateIntegrity::ValidateManifest(Invalid, Base, {}, false, Error));
	IFileManager::Get().DeleteDirectory(*Root, false, true);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateCommitTest, "HotUpdate.Storage.ImmutableCommit",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateCommitTest::RunTest(const FString& Parameters)
{
	const FString Root = FPaths::ProjectSavedDir() / TEXT("HotUpdateTests") / FGuid::NewGuid().ToString(EGuidFormats::Digits);
	FHotUpdateVersionStorage Storage;
	Storage.Initialize(Root);
	FHotUpdateManifest First;
	First.VersionInfo = FHotUpdateVersionInfo::FromString(TEXT("1.0.1"));
	First.InstallId = FGuid::NewGuid().ToString(EGuidFormats::Digits);
	TestTrue(TEXT("Commit first installation"), Storage.CommitInstallation(First));
	FHotUpdateManifest Second = First;
	Second.VersionInfo = FHotUpdateVersionInfo::FromString(TEXT("1.0.2"));
	Second.InstallId = FGuid::NewGuid().ToString(EGuidFormats::Digits);
	TestTrue(TEXT("Commit second installation"), Storage.CommitInstallation(Second));
	TestEqual(TEXT("Previous record retained"), Storage.GetInstallationRecords().Num(), 2);
	// Inconsistent legacy metadata and a crash-left temporary record cannot override a commit.
	TestTrue(TEXT("Write inconsistent legacy version"), Storage.SaveLocalVersion(First.VersionInfo));
	FFileHelper::SaveStringToFile(TEXT("interrupted"), *(Root / TEXT("Records/9999999999999999999_interrupted.json.tmp")));
	FHotUpdateManifest Loaded;
	FHotUpdateVersionInfo Version;
	TestTrue(TEXT("Load active record"), Storage.LoadLocalManifest(Loaded));
	TestTrue(TEXT("Load version from same record"), Storage.LoadLocalVersion(Version));
	TestEqual(TEXT("Latest installation selected"), Loaded.InstallId, Second.InstallId);
	TestTrue(TEXT("Version and manifest agree"), Version == Second.VersionInfo);
	Second.InstallId = TEXT("../invalid");
	TestFalse(TEXT("Invalid commit leaves active untouched"), Storage.CommitInstallation(Second));
	Storage.LoadLocalManifest(Loaded);
	TestTrue(TEXT("Failed commit preserved previous version"), Loaded.VersionInfo == Version);
	TestEqual(TEXT("All install records share the file pool"), Storage.GetInstallationRoot(First), Root / TEXT("Files"));
	TestEqual(TEXT("Rollback does not create another install tree"), Storage.GetInstallationRoot(Second), Storage.GetInstallationRoot(First));
	FHotUpdateManifest Rollback = First;
	Rollback.InstallId = FGuid::NewGuid().ToString(EGuidFormats::Digits);
	TestTrue(TEXT("Commit explicit lower-version rollback"), Storage.CommitInstallation(Rollback));
	TestTrue(TEXT("Load latest commit after rollback"), Storage.LoadLocalManifest(Loaded));
	TestTrue(TEXT("Commit order wins over version number"), Loaded.InstallId == Rollback.InstallId && Loaded.VersionInfo == Rollback.VersionInfo);
	IFileManager::Get().DeleteDirectory(*Root, false, true);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateStrictVersionTest, "HotUpdate.Version.StrictInput",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FHotUpdateStrictVersionTest::RunTest(const FString& Parameters)
{
	for (const TCHAR* Version : {TEXT(""), TEXT("x"), TEXT("1..0"), TEXT(".1"), TEXT("1."), TEXT("1.2.3.4.5"), TEXT("-1.0"), TEXT("2147483648"), TEXT("1/2")})
		TestFalse(Version, FHotUpdateVersionInfo::FromString(Version).bIsValid);
	for (const TCHAR* Version : {TEXT("0"), TEXT("1.0.0"), TEXT("1.2.3.4"), TEXT("2147483647")})
		TestTrue(Version, FHotUpdateVersionInfo::FromString(Version).bIsValid);
	return true;
}
#endif
