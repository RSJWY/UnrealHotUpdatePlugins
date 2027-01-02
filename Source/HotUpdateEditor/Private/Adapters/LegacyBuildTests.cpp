// Copyright czm. All Rights Reserved.

#include "HotUpdateBaseVersionBuilder.h"
#include "HotUpdateCustomPackageBuilder.h"
#include "HotUpdatePatchPackageBuilder.h"

#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateLegacyEarlyExit, "HotUpdate.Editor.Pipeline.EarlyExit",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateLegacyEarlyExit::RunTest(const FString&)
{
	int32 Count = 0;
	FHotUpdateBaseVersionBuilder Base;
	Base.OnBuildComplete.AddLambda([&Count](const FHotUpdateBaseVersionBuildResult& Result)
	{
		if (IsInGameThread() && !Result.bSuccess && !Result.ErrorMessage.IsEmpty()) ++Count;
	});
	FHotUpdateBaseVersionBuildConfig Config;
	Config.VersionString = TEXT("invalid"); // Reject before ApplyProjectVersion writes anything.
	Config.bSynchronousMode = true;
	Base.BuildBaseVersion(Config);
	TestTrue(TEXT("Stack synchronous completion"), Count == 1 && !Base.IsBuilding());
	Config.bSynchronousMode = false;
	Base.BuildBaseVersion(Config);
	TestTrue(TEXT("No AsShared for rejected stack asynchronous request"), Count == 2 && !Base.IsBuilding());

	Count = 0;
	auto Patch = MakeShared<FHotUpdatePatchPackageBuilder>();
	Patch->OnComplete.AddLambda([&Count](const FHotUpdatePatchPackageResult& Result)
	{
		if (IsInGameThread() && !Result.bSuccess && Result.ErrorMessage == TEXT("PrecollectFailure")) ++Count;
	});
	Patch->StartPatchAsync({}, [](FString& Error) { Error = TEXT("PrecollectFailure"); return false; });
	TestTrue(TEXT("Precollection failure delivered once"), Count == 1 && !Patch->IsBuilding());

	Count = 0;
	auto Custom = MakeShared<FHotUpdateCustomPackageBuilder>();
	Custom->OnComplete.AddLambda([&Count](const FHotUpdateCustomPackageResult& Result)
	{
		if (IsInGameThread() && !Result.bSuccess && !Result.ErrorMessage.IsEmpty()) ++Count;
	});
	Custom->BuildCustomPackageAsync({});
	TestTrue(TEXT("Empty selection delivered once"), Count == 1 && !Custom->IsBuilding());
	FHotUpdateCustomPackageConfig Invalid;
	Invalid.UAssetFilePaths.Add(FPaths::ProjectSavedDir() / TEXT("Unmapped.uasset"));
	Invalid.NonAssetFilePaths.Add(TEXT("not_a_fallback.txt"));
	Custom->BuildCustomPackageAsync(Invalid);
	TestTrue(TEXT("Invalid package mixed with non-assets fails before Cook"), Count == 2 && !Custom->IsBuilding());
	return true;
}

namespace HotUpdateLegacyTests
{
	struct FState
	{
		TWeakPtr<FHotUpdateCustomPackageBuilder> Owner;
		int32 Completions = 0;
		bool bGameThread = true;
		bool bFailed = false;
		double Deadline = FPlatformTime::Seconds() + 15;
	};
	class FWaitForOwnerRelease final : public IAutomationLatentCommand
	{
	public:
		FWaitForOwnerRelease(FAutomationTestBase* InTest, TSharedRef<FState> InState) : Test(InTest), State(InState) {}
		bool Update() override
		{
			if (State->Owner.IsValid() && FPlatformTime::Seconds() < State->Deadline) return false;
			Test->TestTrue(TEXT("Worker owner released after game thread delivery"), !State->Owner.IsValid()
				&& State->Completions == 1 && State->bGameThread && State->bFailed);
			return true;
		}
	private:
		FAutomationTestBase* Test;
		TSharedRef<FState> State;
	};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateLegacyOwner, "HotUpdate.Editor.Pipeline.OwnerRelease",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateLegacyOwner::RunTest(const FString&)
{
	using namespace HotUpdateLegacyTests;
	auto State = MakeShared<FState>();
	auto Custom = MakeShared<FHotUpdateCustomPackageBuilder>();
	State->Owner = Custom;
	Custom->OnComplete.AddLambda([State](const FHotUpdateCustomPackageResult& Result)
	{
		++State->Completions;
		State->bGameThread &= IsInGameThread();
		State->bFailed = !Result.bSuccess && !Result.ErrorMessage.IsEmpty();
	});
	FHotUpdateCustomPackageConfig Request;
	Request.bSkipBuild = true;
	Request.NonAssetFilePaths.Add(FPaths::ProjectSavedDir() / FGuid::NewGuid().ToString() / TEXT("missing.txt"));
	AddExpectedMessage(TEXT("跳过不存在的非资产文件"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	Custom->BuildCustomPackageAsync(Request);
	TestTrue(TEXT("Retained until game thread delivery"), Custom->IsBuilding());
	ADD_LATENT_AUTOMATION_COMMAND(FWaitForOwnerRelease(this, State));
	return true;
}
#endif
