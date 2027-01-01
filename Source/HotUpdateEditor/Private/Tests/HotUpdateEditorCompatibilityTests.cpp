// Copyright czm. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS

#include "HotUpdateBaseVersionBuilder.h"
#include "HotUpdateCommandlet.h"
#include "HotUpdateEditorSettings.h"
#include "HotUpdateEditorTypes.h"
#include "Misc/AutomationTest.h"
#include "UObject/Class.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateEditorReflectionTest, "HotUpdate.Editor.Compatibility.Reflection",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateEditorReflectionTest::RunTest(const FString& Parameters)
{
	// 直接比较注册名，防止 Redirect 让已移动的类型看似仍能加载。
	const auto CheckPath = [this](const UObject* Type, const TCHAR* Name)
	{
		TestEqualSensitive(Name, Type->GetPathName(), FString(TEXT("/Script/HotUpdateEditor.")) + Name);
	};
	CheckPath(UHotUpdateEditorSettings::StaticClass(), TEXT("HotUpdateEditorSettings"));
	CheckPath(UHotUpdateCommandlet::StaticClass(), TEXT("HotUpdateCommandlet"));
	CheckPath(FHotUpdateBaseVersionBuildConfig::StaticStruct(), TEXT("HotUpdateBaseVersionBuildConfig"));
	CheckPath(FHotUpdatePatchPackageConfig::StaticStruct(), TEXT("HotUpdatePatchPackageConfig"));
	CheckPath(FHotUpdateCustomPackageConfig::StaticStruct(), TEXT("HotUpdateCustomPackageConfig"));
	CheckPath(FHotUpdateEditorVersionInfo::StaticStruct(), TEXT("HotUpdateEditorVersionInfo"));
	CheckPath(FHotUpdateDiffReport::StaticStruct(), TEXT("HotUpdateDiffReport"));

	const UHotUpdateEditorSettings* Settings = GetDefault<UHotUpdateEditorSettings>();
	TestEqual(TEXT("Config file"), Settings->GetClass()->ClassConfigName, FName(TEXT("Editor")));
	TestEqual(TEXT("Settings category"), Settings->GetCategoryName(), FName(TEXT("Plugins")));
	TestEqual(TEXT("Settings section"), Settings->GetSectionName(), FName(TEXT("HotUpdate")));

	// VersionRegistry.json 存储整数；即使名称不变，枚举改序也会读错平台。
	const UEnum* Platform = StaticEnum<EHotUpdatePlatform>();
	CheckPath(Platform, TEXT("EHotUpdatePlatform"));
	TestEqual(TEXT("Windows"), Platform->GetValueByNameString(TEXT("Windows")), int64(0));
	TestEqual(TEXT("Android"), Platform->GetValueByNameString(TEXT("Android")), int64(1));
	TestEqual(TEXT("IOS"), Platform->GetValueByNameString(TEXT("IOS")), int64(2));
	TestEqual(TEXT("Linux"), Platform->GetValueByNameString(TEXT("Linux")), int64(3));
	return !HasAnyErrors();
}

#endif // WITH_DEV_AUTOMATION_TESTS
