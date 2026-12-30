// Copyright czm. All Rights Reserved.
#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"
#include "Tests/AutomationEditorCommon.h"
#include "Tests/AutomationCommon.h"
#include "Misc/Paths.h"
#include "Editor.h"
#include "Engine/World.h"
#include "Engine/GameInstance.h"
#include "Core/HotUpdateManager.h"
#include "Core/HotUpdateSettings.h"
#include "HotUpdateStartWidget.h"
#include "Blueprint/WidgetBlueprintLibrary.h"

DEFINE_LATENT_AUTOMATION_COMMAND_ONE_PARAMETER(FHotUpdateEnterFromStart, FAutomationTestBase*, Test);
bool FHotUpdateEnterFromStart::Update()
{
	UWorld* World = GEditor ? GEditor->PlayWorld : nullptr;
	if (!World) { Test->AddError(TEXT("PIE world was not created")); return true; }
	UHotUpdateManager* Manager = World->GetGameInstance()->GetSubsystem<UHotUpdateManager>();
	if (!Test->TestNotNull(TEXT("Runtime subsystem exists in PIE"), Manager)) return true;
	Test->TestTrue(TEXT("Started from plugin launcher map"), World->GetPackage()->GetName().Contains(TEXT("Start")));
	Test->TestTrue(TEXT("Editor development resources are ready"), Manager->CanEnterGame());
	Test->TestTrue(TEXT("Base version available in PIE"), Manager->GetBaseVersion().bIsValid);
	Manager->CancelDownload();
	UHotUpdateSettings::Get()->bAutoEnterTargetMap = false;
	TArray<UUserWidget*> Widgets;
	UWidgetBlueprintLibrary::GetAllWidgetsOfClass(World, Widgets, UHotUpdateStartWidget::StaticClass(), true);
	if (!Test->TestEqual(TEXT("Launcher widget created"), Widgets.Num(), 1)) return true;
	CastChecked<UHotUpdateStartWidget>(Widgets[0])->EnterTargetMap();
	return true;
}

DEFINE_LATENT_AUTOMATION_COMMAND_ONE_PARAMETER(FHotUpdateCheckTargetMap, FAutomationTestBase*, Test);
bool FHotUpdateCheckTargetMap::Update()
{
	UWorld* World = GEditor ? GEditor->PlayWorld : nullptr;
	Test->TestTrue(TEXT("Manual guarded entry reached configured target map"),
		World && World->GetPackage()->GetName().Contains(FPaths::GetBaseFilename(UHotUpdateSettings::Get()->TargetGameMap)));
	UHotUpdateSettings::Get()->Reload();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateStartupPIETest, "HotUpdate.Startup.PIEManualEntry",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FHotUpdateStartupPIETest::RunTest(const FString& Parameters)
{
	if (GEditor->PlayWorld) { AddError(TEXT("An existing PIE session must not be interrupted")); return false; }
	ADD_LATENT_AUTOMATION_COMMAND(FEditorLoadMap(TEXT("/HotUpdatePlugin/Maps/Start")));
	ADD_LATENT_AUTOMATION_COMMAND(FStartPIECommand(false));
	ADD_LATENT_AUTOMATION_COMMAND(FWaitLatentCommand(0.2f));
	ADD_LATENT_AUTOMATION_COMMAND(FHotUpdateEnterFromStart(this));
	ADD_LATENT_AUTOMATION_COMMAND(FWaitLatentCommand(2.0f));
	ADD_LATENT_AUTOMATION_COMMAND(FHotUpdateCheckTargetMap(this));
	ADD_LATENT_AUTOMATION_COMMAND(FEndPlayMapCommand());
	return true;
}
#endif
