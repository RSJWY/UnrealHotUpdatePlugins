// Copyright czm. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS

#include "Misc/AutomationTest.h"
#include "Modules/ModuleManager.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateCoreModuleLoadTest, "HotUpdate.Core.Module.Load",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateCoreModuleLoadTest::RunTest(const FString& Parameters)
{
	// 只查询启动结果，不能由测试主动加载模块来掩盖登记错误。
	return TestTrue(TEXT("HotUpdateCore should already be loaded at startup"),
		FModuleManager::Get().IsModuleLoaded(TEXT("HotUpdateCore")));
}

#endif // WITH_DEV_AUTOMATION_TESTS
