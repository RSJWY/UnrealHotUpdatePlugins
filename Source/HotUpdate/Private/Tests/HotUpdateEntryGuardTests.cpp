// Copyright czm. All Rights Reserved.
#if WITH_DEV_AUTOMATION_TESTS
#include "Core/HotUpdateManager.h"
#include "HotUpdateStartWidget.h"
#include "Engine/GameInstance.h"
#include "Components/TextBlock.h"
#include "Misc/AutomationTest.h"
#include "Misc/Paths.h"
#include "HAL/FileManager.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateEntryGuardTest, "HotUpdate.Startup.ReadinessAndCommitFailure",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FHotUpdateEntryGuardTest::RunTest(const FString& Parameters)
{
	UGameInstance* Instance = NewObject<UGameInstance>();
	UHotUpdateManager* Manager = NewObject<UHotUpdateManager>(Instance);
	UHotUpdateStartWidget* Widget = NewObject<UHotUpdateStartWidget>();
	Widget->Initialize();
	Widget->BuildLayout();
	Widget->HotUpdateManager = Manager;
	Manager->ResourceStatus = TEXT("需要补齐资源");
	TestFalse(TEXT("Incomplete resources block entry"), Manager->CanEnterGame());
	Widget->EnterTargetMap();
	TestTrue(TEXT("Blueprint entry executes the final guard"), Widget->StatusText->GetText().ToString().Contains(TEXT("需要更新或修复")));
	Manager->bResourcesReady = true;
	Manager->CurrentState = EHotUpdateState::Failed;
	TestTrue(TEXT("Update failure preserves usable local resources"), Manager->CanEnterGame());
	Manager->ActiveUpdateMode = EHotUpdateMode::Local;
	Manager->bMinimalPackage = false;
	Manager->bResourcesReady = false;
	TestFalse(TEXT("Offline full base cannot bypass failed package validation"), Manager->CanEnterGame());
	Manager->ActiveUpdateMode = EHotUpdateMode::Online;
	Manager->bResourcesReady = true;
	Manager->bVerificationRunning = true;
	TestFalse(TEXT("Entry blocked while full set is being verified"), Manager->CanEnterGame());
	Manager->bVerificationRunning = false;
	Manager->CurrentState = EHotUpdateState::Installing;
	TestFalse(TEXT("Entry blocked during resource switch"), Manager->CanEnterGame());

	const FString Root = FPaths::ProjectSavedDir() / TEXT("HotUpdateTests") / FGuid::NewGuid().ToString(EGuidFormats::Digits);
	Manager->VersionStorage = MakeUnique<FHotUpdateVersionStorage>();
	Manager->VersionStorage->Initialize(Root);
	Manager->PakManager = MakeUnique<FHotUpdatePakManager>();
	Manager->PakManager->Initialize(Root);
	Manager->CurrentVersion = FHotUpdateVersionInfo::FromString(TEXT("1.0.1"));
	Manager->ActiveManifest.VersionInfo = Manager->CurrentVersion;
	Manager->ActiveManifest.InstallId = FGuid::NewGuid().ToString(EGuidFormats::Digits);
	TestTrue(TEXT("Previously installed record saved"), Manager->VersionStorage->CommitInstallation(Manager->ActiveManifest));
	Manager->LatestVersion = FHotUpdateVersionInfo::FromString(TEXT("1.0.2"));
	Manager->CachedServerManifest.VersionInfo = Manager->LatestVersion;
	Manager->CachedServerManifest.InstallId = TEXT("invalid-commit-id");
	Manager->ActiveRoot = Root;
	Manager->CandidateRoot = Root / TEXT("candidate");
	Manager->FinishApply(true, TEXT(""));
	TestTrue(TEXT("Commit rejection reports update failure"), Manager->GetCurrentState() == EHotUpdateState::Failed);
	TestTrue(TEXT("Commit rejection preserves runnable state"), Manager->CanEnterGame());
	TestTrue(TEXT("Commit rejection preserves current version"), Manager->GetCurrentVersion() == Manager->ActiveManifest.VersionInfo);
	FHotUpdateManifest Loaded;
	Manager->VersionStorage->LoadLocalManifest(Loaded);
	TestTrue(TEXT("Restart still sees the previous coherent record"), Loaded.VersionInfo == Manager->GetCurrentVersion());
	IFileManager::Get().DeleteDirectory(*Root, false, true);
	return true;
}
#endif
