// Copyright czm. All Rights Reserved.

#include "HotUpdateBaseVersionBuilder.h"
#include "HotUpdateCustomPackageBuilder.h"
#include "HotUpdatePatchPackageBuilder.h"

#if WITH_DEV_AUTOMATION_TESTS
#include "HAL/FileManager.h"
#include "Misc/AutomationTest.h"
#include "Misc/Guid.h"
#include "Misc/Paths.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateLegacyEarlyExit, "HotUpdate.Editor.Pipeline.EarlyExit",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateLegacyEarlyExit::RunTest(const FString&)
{
	struct FCompletion
	{
		bool bGameThread;
		bool bSuccess;
		FString ErrorMessage;
	};
	auto Completions = MakeShared<TArray<FCompletion>>();
	const auto Record = [Completions](const auto& Result)
	{
		Completions->Add({ IsInGameThread(), Result.bSuccess, Result.ErrorMessage });
	};
	const auto CheckExit = [this, Completions](const FString& Scenario, bool bIsBuilding, const FString& ExpectedError)
	{
		TestEqual(Scenario + TEXT(": total callbacks"), Completions->Num(), 1);
		TestFalse(Scenario + TEXT(": still building"), bIsBuilding);
		for (const auto& Event : *Completions)
		{
			TestTrue(Scenario + TEXT(": game thread"), Event.bGameThread);
			TestFalse(Scenario + TEXT(": unexpected success"), Event.bSuccess);
			TestFalse(Scenario + TEXT(": empty error"), Event.ErrorMessage.IsEmpty());
			TestEqual(Scenario + TEXT(": error"), Event.ErrorMessage, ExpectedError);
		}
		Completions->Reset();
	};

	FHotUpdateBaseVersionBuilder Base;
	Base.OnBuildComplete.AddLambda(Record);
	FHotUpdateBaseVersionBuildConfig Config;
	Config.VersionString = TEXT("invalid"); // Reject before ApplyProjectVersion writes anything.
	Config.bSynchronousMode = true;
	Base.BuildBaseVersion(Config);
	CheckExit(TEXT("Stack synchronous completion"), Base.IsBuilding(),
		TEXT("版本号应为 1 到 4 段非负整数，例如 1.0.0；请在游戏线程应用。"));
	Config.bSynchronousMode = false;
	Base.BuildBaseVersion(Config);
	CheckExit(TEXT("No AsShared for rejected stack asynchronous request"), Base.IsBuilding(), TEXT("无法启动异步构建"));

	auto Patch = MakeShared<FHotUpdatePatchPackageBuilder>();
	Patch->OnComplete.AddLambda(Record);
	Patch->StartPatchAsync({}, [](FString& Error) { Error = TEXT("PrecollectFailure"); return false; });
	CheckExit(TEXT("Precollection failure delivered once"), Patch->IsBuilding(), TEXT("PrecollectFailure"));
	Patch->StartPatchAsync({}, [Patch](FString&) { Patch->CancelBuild(); return true; });
	CheckExit(TEXT("Cancelled during precollection, no worker started"), Patch->IsBuilding(), TEXT("构建已取消"));

	auto Custom = MakeShared<FHotUpdateCustomPackageBuilder>();
	Custom->OnComplete.AddLambda(Record);
	Custom->BuildCustomPackageAsync({});
	CheckExit(TEXT("Empty selection delivered once"), Custom->IsBuilding(), TEXT("没有找到可打包的资源"));
	FHotUpdateCustomPackageConfig Invalid;
	Invalid.UAssetFilePaths.Add(FPaths::ProjectSavedDir() / TEXT("Unmapped.uasset"));
	Invalid.NonAssetFilePaths.Add(TEXT("not_a_fallback.txt"));
	Custom->BuildCustomPackageAsync(Invalid);
	CheckExit(TEXT("Invalid package mixed with non-assets fails before Cook"), Custom->IsBuilding(), TEXT("无法解析选中的资产路径"));
	return true;
}

namespace HotUpdateLegacyTests
{
	struct FState
	{
		TWeakPtr<FHotUpdateCustomPackageBuilder> Owner;
		TWeakPtr<FHotUpdateBaseVersionBuilder> BaseOwner;
		FString Stage;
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
			const bool bRetained = State->Owner.IsValid() || State->BaseOwner.IsValid();
			if (bRetained && FPlatformTime::Seconds() < State->Deadline) return false;
			Test->TestTrue(TEXT("Worker owner released after game thread delivery"), !bRetained
				&& State->Completions == 1 && State->bGameThread && State->bFailed);
			if (!bRetained && !State->Stage.IsEmpty())
			{
				Test->TestTrue(TEXT("Only the empty test stage remains"),
					IFileManager::Get().DeleteDirectory(*State->Stage)
					&& IFileManager::Get().DeleteDirectory(*FPaths::GetPath(State->Stage)));
			}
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

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateLegacyManifestCancel, "HotUpdate.Editor.Pipeline.LegacyManifestCancel",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateLegacyManifestCancel::RunTest(const FString&)
{
	using namespace HotUpdateLegacyTests;
	auto State = MakeShared<FState>();
	auto Base = MakeShared<FHotUpdateBaseVersionBuilder>();
	State->BaseOwner = Base;
	// 直接进入 UAT 后的交接，不启动工具、不应用版本、不提供任何可发布的首包身份。
	auto& Config = Base->CurrentConfig;
	Config.VersionString = FGuid::NewGuid().ToString(EGuidFormats::Digits);
	Config.OutputDirectory = FPaths::AutomationTransientDir();
	Config.MinimalPackageConfig.bEnableMinimalPackage = true;
	const FString Root = Config.OutputDirectory / Config.VersionString;
	State->Stage = Root / TEXT("Windows");
	auto& Files = IFileManager::Get();
	if (!TestTrue(TEXT("New test stage"), !Files.DirectoryExists(*Root) && Files.MakeDirectory(*State->Stage, true)))
	{
		return false;
	}
	Base->OnBuildComplete.AddLambda([State](const FHotUpdateBaseVersionBuildResult& Result)
	{
		++State->Completions;
		State->bGameThread &= IsInGameThread();
		State->bFailed = !Result.bSuccess && Result.ErrorMessage == TEXT("构建已取消") && Result.ResourceHashPath.IsEmpty();
	});
	Base->bIsBuilding = true;
	Base->FinishBuild({});
	TestTrue(TEXT("Manifest completion is deferred until worker delivery"), Base->IsBuilding() && State->Completions == 0);
	Base->CancelBuild();
	ADD_LATENT_AUTOMATION_COMMAND(FWaitForOwnerRelease(this, State));
	return true;
}
#endif
