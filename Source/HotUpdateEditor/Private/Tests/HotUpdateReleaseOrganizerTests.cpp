// Copyright czm. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS
#include "HotUpdateReleaseOrganizer.h"
#include "Core/HotUpdateFileUtils.h"
#include "HAL/FileManager.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "Misc/Guid.h"
#include "Misc/Paths.h"

namespace HotUpdateReleaseOrganizerTests
{
	static FHotUpdateContainerInfo MakeFileContainer(const FString& Name, const FString& Origin, const FString& Directory, const FString& Contents)
	{
		FHotUpdateContainerInfo Container;
		Container.ContainerName = Name;
		Container.OriginVersion = Origin;
		Container.ContainerType = EHotUpdateContainerType::Patch;
		Container.PakFile.Path = TEXT("Paks") / Name + TEXT(".pak");
		Container.PakFile.Size = Contents.Len();
		const FString Path = Directory / Container.PakFile.Path;
		IFileManager::Get().MakeDirectory(*FPaths::GetPath(Path), true);
		FFileHelper::SaveStringToFile(Contents, *Path, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
		Container.PakFile.Hash = UHotUpdateFileUtils::CalculateFileHash(Path);
		return Container;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateReleaseOrganizationTest, "HotUpdate.Editor.ReleaseOrganization.Layouts",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateReleaseOrganizationTest::RunTest(const FString& Parameters)
{
	using namespace HotUpdateReleaseOrganizerTests;
	const FString Root = FPaths::ProjectSavedDir() / TEXT("HotUpdateTests/ReleaseOrganizer") / FGuid::NewGuid().ToString();
	const FString BaseDir = Root / TEXT("Build/Base/1.0.0/Windows");
	const FString PatchDir = Root / TEXT("Build/Versions/1.0.1/Windows");
	const TMap<FString, FString> SourceDirectories = { { TEXT("1.0.0"), BaseDir }, { TEXT("1.0.1"), PatchDir } };

	FHotUpdateManifest Manifest;
	Manifest.BaseVersion = TEXT("1.0.0");
	Manifest.VersionInfo = FHotUpdateVersionInfo::FromString(TEXT("1.0.1"));
	Manifest.VersionInfo.Platform = TEXT("Windows");
	Manifest.Containers.Add(MakeFileContainer(TEXT("A"), TEXT("1.0.0"), BaseDir, TEXT("base contents")));
	Manifest.Containers.Add(MakeFileContainer(TEXT("B"), TEXT("1.0.1"), PatchDir, TEXT("patch contents")));
	FFileHelper::SaveStringToFile(TEXT("unrelated"), *(BaseDir / TEXT("Paks/Unrelated.pak")));
	const bool bManifestSaved = UHotUpdateFileUtils::SaveManifestToFile(PatchDir / TEXT("manifest.json"), Manifest);

	FHotUpdateReleaseOrganizeConfig Config;
	Config.TargetVersion.VersionString = TEXT("1.0.1");
	Config.TargetVersion.Platform = EHotUpdatePlatform::Windows;
	Config.TargetVersion.FileManifestPath = PatchDir / TEXT("filemanifest.json");
	Config.ResolveSourceDirectory = [&SourceDirectories](const FString& Origin)
	{
		const FString* Directory = SourceDirectories.Find(Origin);
		return Directory ? *Directory : FString();
	};
	Config.bAllowRollback = true;
	Config.Layout = EHotUpdateReleaseLayout::Online;
	Config.OutputDirectory = Root / TEXT("Online");
	const FHotUpdateReleaseOrganizeResult Online = FHotUpdateReleaseOrganizer::Organize(Config);

	TestTrue(TEXT("Target manifest saves"), bManifestSaved);
	TestTrue(TEXT("Online organization succeeds"), Online.bSuccess);
	TestEqual(TEXT("Only two referenced files are copied"), Online.FileCount, 2);
	TestTrue(TEXT("Online base origin path"), FPaths::FileExists(Config.OutputDirectory / TEXT("1.0.0/Windows/Paks/A.pak")));
	TestTrue(TEXT("Online patch origin path"), FPaths::FileExists(Config.OutputDirectory / TEXT("1.0.1/Windows/Paks/B.pak")));
	TestTrue(TEXT("Online target manifest"), FPaths::FileExists(Config.OutputDirectory / TEXT("1.0.1/Windows/manifest.json")));
	TestFalse(TEXT("Unrelated build file is excluded"), FPaths::FileExists(Config.OutputDirectory / TEXT("1.0.0/Windows/Paks/Unrelated.pak")));
	FString LatestJson;
	FFileHelper::LoadFileToString(LatestJson, *(Config.OutputDirectory / TEXT("latest.json")));
	LatestJson.ReplaceInline(TEXT(" "), TEXT(""));
	TestTrue(TEXT("Online latest uses version-only entry"), LatestJson.Contains(TEXT("\"version\"")));
	TestTrue(TEXT("Explicit rollback authorization is preserved"), LatestJson.Contains(TEXT("\"allowRollback\":true")));
	const FHotUpdateReleaseOrganizeResult NonEmpty = FHotUpdateReleaseOrganizer::Organize(Config);
	TestFalse(TEXT("Non-empty output is never overwritten"), NonEmpty.bSuccess);

	Config.Layout = EHotUpdateReleaseLayout::Offline;
	Config.OutputDirectory = Root / TEXT("Offline");
	const FHotUpdateReleaseOrganizeResult Offline = FHotUpdateReleaseOrganizer::Organize(Config);
	TestTrue(TEXT("Offline organization succeeds"), Offline.bSuccess);
	TestTrue(TEXT("Offline root manifest"), FPaths::FileExists(Config.OutputDirectory / TEXT("manifest.json")));
	TestTrue(TEXT("Offline base direct path"), FPaths::FileExists(Config.OutputDirectory / TEXT("1.0.0/Paks/A.pak")));
	TestTrue(TEXT("Offline patch direct path"), FPaths::FileExists(Config.OutputDirectory / TEXT("1.0.1/Paks/B.pak")));
	TestFalse(TEXT("Offline output has no latest entry"), FPaths::FileExists(Config.OutputDirectory / TEXT("latest.json")));

	FFileHelper::SaveStringToFile(TEXT("tampered!!!!!!"), *(PatchDir / TEXT("Paks/B.pak")));
	Config.OutputDirectory = Root / TEXT("Corrupt");
	const FHotUpdateReleaseOrganizeResult Corrupt = FHotUpdateReleaseOrganizer::Organize(Config);
	TestFalse(TEXT("Corrupt source is rejected"), Corrupt.bSuccess);
	TestTrue(TEXT("Corrupt source error identifies validation"), Corrupt.ErrorMessage.Contains(TEXT("校验失败")));

	IFileManager::Get().DeleteDirectory(*Root, false, true);
	return true;
}
#endif
