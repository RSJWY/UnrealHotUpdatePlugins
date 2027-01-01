// Copyright czm. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS

#include "HotUpdateUtils.h"
#include "HotUpdateVersionManager.h"
#include "Misc/AutomationTest.h"
#include "Misc/Paths.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdatePathCompatibilityTest, "HotUpdate.Editor.Paths.Compatibility",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdatePathCompatibilityTest::RunTest(const FString& Parameters)
{
	// 仅调用旧接口的纯路径计算，不加载用户注册表。
	const FString Saved = FPaths::ProjectSavedDir();
	const FString Build = Saved / TEXT("HotUpdateBuild");
	const FString Versions = Build / TEXT("Versions");
	TestEqualSensitive(TEXT("Build"), HotUpdateUtils::GetBuildRootDir(), Build);
	TestEqualSensitive(TEXT("Base"), HotUpdateUtils::GetBaseBuildRootDir(), Build / TEXT("Base"));
	TestEqualSensitive(TEXT("Versions"), FHotUpdateVersionManager::GetVersionRootDir(), Versions);
	TestEqualSensitive(TEXT("Custom packages"), HotUpdateUtils::GetCustomPackagesRootDir(), Build / TEXT("CustomPackages"));
	TestEqualSensitive(TEXT("IoStore cook"), HotUpdateUtils::GetIoStoreCookRootDir(), Build / TEXT("IoStoreCook"));
	TestEqualSensitive(TEXT("IoStore temp"), HotUpdateUtils::GetIoStoreTempRootDir(), Build / TEXT("Temp/IoStore"));
	TestEqualSensitive(TEXT("Legacy versions"), HotUpdateUtils::GetLegacyVersionRootDir(), Saved / TEXT("HotUpdateVersions"));
	TestEqualSensitive(TEXT("Legacy base"), HotUpdateUtils::GetLegacyBaseBuildRootDir(), Saved / TEXT("BaseVersionBuilds"));
	TestEqualSensitive(TEXT("Legacy custom"), HotUpdateUtils::GetLegacyCustomPackagesRootDir(), Saved / TEXT("HotUpdateCustomPackages"));
	TestEqualSensitive(TEXT("Legacy path remap"), HotUpdateUtils::RemapLegacyBuildPath(Saved / TEXT("HotUpdateVersions/v")), Versions / TEXT("v"));

	using EPlatform = EHotUpdatePlatform;
	using ETexture = EHotUpdateAndroidTextureFormat;
	const struct
	{
		EPlatform Platform;
		const TCHAR* Name;
		const TCHAR* UAT;
	} Platforms[] = {
		{ EPlatform::Windows, TEXT("Windows"), TEXT("Win64") },
		{ EPlatform::Android, TEXT("Android"), TEXT("Android") },
		{ EPlatform::IOS, TEXT("IOS"), TEXT("IOS") },
		{ EPlatform::Linux, TEXT("Linux"), TEXT("Linux") },
	};
	const struct
	{
		ETexture Texture;
		const TCHAR* AndroidDir;
	} Textures[] = {
		{ ETexture::ETC2, TEXT("Android_ETC2") },
		{ ETexture::ASTC, TEXT("Android_ASTC") },
		{ ETexture::DXT, TEXT("Android_DXT") },
		{ ETexture::Multi, TEXT("Android") },
	};
	const FString Version = TEXT("1.2.3");
	for (const auto& Entry : Platforms)
	{
		const EPlatform Platform = Entry.Platform;
		TestEqualSensitive(TEXT("Platform"), *HotUpdateUtils::GetPlatformString(Platform), Entry.Name);
		TestEqualSensitive(TEXT("UAT"), *HotUpdateUtils::GetPlatformDirectoryName(Platform), Entry.UAT);
		TestEqualSensitive(TEXT("Default cooked"), HotUpdateUtils::GetCookedPlatformDir(Platform), Saved / TEXT("Cooked") / Entry.Name);
		TestEqualSensitive(TEXT("Default version"), FHotUpdateVersionManager::GetVersionDir(Version, Platform), Versions / Version / Entry.Name);
		for (const auto& Format : Textures)
		{
			const FString Dir = Platform == EPlatform::Android ? Format.AndroidDir : Entry.Name;
			TestEqualSensitive(TEXT("Platform directory"), HotUpdateUtils::GetPlatformDirName(Platform, Format.Texture), Dir);
			TestEqualSensitive(TEXT("Cooked"), HotUpdateUtils::GetCookedPlatformDir(Platform, Format.Texture), Saved / TEXT("Cooked") / Dir);
			TestEqualSensitive(TEXT("Version"), FHotUpdateVersionManager::GetVersionDir(Version, Platform, Format.Texture), Versions / Version / Dir);
		}
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
