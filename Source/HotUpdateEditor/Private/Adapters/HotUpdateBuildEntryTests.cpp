// Copyright czm. All Rights Reserved.

#include "Adapters/HotUpdateBuildEntry.h"

#if WITH_DEV_AUTOMATION_TESTS
#include "HotUpdateCustomPackageBuilder.h"
#include "HotUpdatePatchPackageBuilder.h"
#include "Misc/AutomationTest.h"

namespace HotUpdateEntryTests
{
	struct FTool final : IHotUpdateContainerTool
	{
		int32 Containers = 0;
		FHotUpdateContainerToolResult Build(const FHotUpdateContainerToolInput&) override
		{
			++Containers;
			FHotUpdateContainerToolResult Result;
			Result.ErrorMessage = TEXT("InjectedPackagingError");
			return Result;
		}
	};

	struct FProbe
	{
		TArray<FName> Calls;
		TArray<FName> Progress;
		TArray<FString> Log;
		FName Failure;
		int32 Compile = 0, Cook = 0, Register = 0;
		int32 Notifications = 0;
		bool bNoOutput = false;
		FHotUpdatePatchPackageResult Result;
	};

	static FHotUpdatePatchPackageConfig Config()
	{
		FHotUpdatePatchPackageConfig Request;
		Request.PatchVersion = TEXT("2.1.0");
		Request.BaseVersion = TEXT("2.0.0");
		Request.BaseFileManifestPath.FilePath = TEXT("not-a-real-baseline.json");
		Request.bSynchronousMode = true;
		return Request;
	}

	static FHotUpdateBuildEntry::FInjection Hooks(TSharedRef<FProbe> Probe, TSharedRef<FTool> Tool)
	{
		return { Tool, [Probe](const FHotUpdateBuildStep& Step, FHotUpdateBuildContext& Context,
			const FHotUpdateBuildCancellation&)
		{
			Probe->Calls.Add(Step.StepId);
			if (Step.StepId == TEXT("Compile")) ++Probe->Compile;
			if (Step.StepId == TEXT("Cook")) ++Probe->Cook;
			if (Step.Role == EHotUpdateStepRole::Commit) ++Probe->Register;
			FHotUpdateStepResult Result;
			if (Step.StepId == Probe->Failure)
			{
				if (Step.Role == EHotUpdateStepRole::Analysis)
				{
					Result.Action = EHotUpdateStepAction::StopNoChanges;
					return Result;
				}
				const FString Error = Step.StepId == TEXT("BuildAndVerifyContainers")
					? Context.ContainerTool->Build({}).ErrorMessage : Step.StepId.ToString();
				Result.Diagnostics.Add({ TEXT("Injected"), EHotUpdateDiagnosticSeverity::Error, {}, {}, Error, {} });
				return Result;
			}
			Result.Action = EHotUpdateStepAction::Continue;
			Result.bCommitted = Step.Role == EHotUpdateStepRole::Commit;
			return Result;
		}, [Probe](const FString& Line) { Probe->Log.Add(Line); },
		[Probe](FHotUpdateBuildProgress Event) { Probe->Progress.Add(Event.StepId); } };
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateEntryRoutes, "HotUpdate.Editor.Pipeline.EntryRoutes",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateEntryRoutes::RunTest(const FString&)
{
	using namespace HotUpdateEntryTests;
	FHotUpdatePatchPackageBuilder Stack;
	for (FName At : { FName(TEXT("PlanPatch")), FName(TEXT("Compile")), FName(TEXT("Cook")),
		FName(TEXT("BuildAndVerifyContainers")), FName(TEXT("CommitAndRegister")) })
	{
		auto Probe = MakeShared<FProbe>();
		Probe->Failure = At;
		auto Tool = MakeShared<FTool>();
		FHotUpdateBuildEntry Entry(Hooks(Probe, Tool));
		const auto Result = Entry.Patch(Stack, Config(), EHotUpdateAndroidTextureFormat::Multi);
		const bool bEmpty = At == TEXT("PlanPatch");
		TestTrue(TEXT("NoChanges is not a published version"), Result.bSuccess == bEmpty && Result.bNoChanges == bEmpty
			&& Result.ManifestFilePath.IsEmpty() && !Result.ErrorMessage.IsEmpty());
		TestTrue(TEXT("Only the selected route runs; log and progress captured"), Probe->Log.Num() == 1
			&& Probe->Log[0].Contains(TEXT("Pipeline RunId=")) && Probe->Progress == Probe->Calls
			&& !Probe->Calls.IsEmpty() && Probe->Calls.Last() == At);
		TestTrue(TEXT("Tool boundaries"), Probe->Compile == int32(!bEmpty) && Probe->Cook == int32(!bEmpty && At != TEXT("Compile"))
			&& Tool->Containers == int32(At == TEXT("BuildAndVerifyContainers")) && Probe->Register == int32(At == TEXT("CommitAndRegister")));
		if (!bEmpty) TestEqual(TEXT("Failure never falls back"), Result.ErrorMessage,
			At == TEXT("BuildAndVerifyContainers") ? FString(TEXT("InjectedPackagingError")) : At.ToString());
	}
	auto Probe = MakeShared<FProbe>();
	FHotUpdateBuildEntry Entry(Hooks(Probe, MakeShared<FTool>()));
	int32 Rejections = 0;
	Stack.OnComplete.AddLambda([&Rejections](const FHotUpdatePatchPackageResult& Error)
	{
		if (!Error.bSuccess && !Error.ErrorMessage.IsEmpty()) ++Rejections;
	});
	const auto NoOwner = Entry.Patch(Stack, {}, EHotUpdateAndroidTextureFormat::Multi);
	TestTrue(TEXT("Async stack rejected exactly once"), !NoOwner.bSuccess && Rejections == 1
		&& !NoOwner.ErrorMessage.IsEmpty() && Probe->Log.Num() == 1 && Probe->Calls.IsEmpty());
	Probe->Log.Reset();
	auto BadConfig = Config();
	BadConfig.BaseVersion.Reset();
	const auto Invalid = Entry.Patch(Stack, BadConfig, EHotUpdateAndroidTextureFormat::Multi);
	TestTrue(TEXT("Bad input never falls back"), !Invalid.bSuccess && !Invalid.ErrorMessage.IsEmpty()
		&& Probe->Log.Num() == 1 && Probe->Calls.IsEmpty());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateEntryPanel, "HotUpdate.Editor.Pipeline.EntryPanel",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateEntryPanel::RunTest(const FString&)
{
	using namespace HotUpdateEntryTests;
	auto Probe = MakeShared<FProbe>();
	Probe->Failure = TEXT("PlanPatch");
	auto Entry = MakeShared<FHotUpdateBuildEntry>(Hooks(Probe, MakeShared<FTool>()));
	auto Builder = MakeShared<FHotUpdatePatchPackageBuilder>();
	Builder->OnComplete.AddLambda([Probe](const FHotUpdatePatchPackageResult& Result)
	{
		++Probe->Notifications;
		Probe->Result = Result;
	});
	auto Request = Config();
	Request.bSynchronousMode = false;
	Entry->Patch(*Builder, Request, EHotUpdateAndroidTextureFormat::Multi);
	AddCommand(new FUntilCommand([this, Entry, Builder, Probe]()
	{
		if (!Probe->Notifications) return false;
		TestTrue(TEXT("Panel receives NoChanges once without artifacts"), Probe->Notifications == 1
			&& Probe->Result.bNoChanges && Probe->Result.bSuccess && Probe->Result.ManifestFilePath.IsEmpty()
			&& Probe->Calls.Num() == 2 && Probe->Progress == Probe->Calls && Probe->Log.Num() == 1);
		return true;
	}, [this] { AddError(TEXT("Panel callback timeout")); return true; }, 15.f));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateEntryNoChanges, "HotUpdate.Editor.Pipeline.EntryNoChanges",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateEntryNoChanges::RunTest(const FString&)
{
	using namespace HotUpdateEntryTests;
	const auto StoppedAtAnalysis = [](const FProbe& Probe, const FTool& Tool)
	{
		return Probe.Notifications == 1 && Probe.bNoOutput && Probe.Calls.Num() == 2
			&& Probe.Calls.Last() == Probe.Failure && Probe.Progress == Probe.Calls && Probe.Log.Num() == 1
			&& Probe.Compile == 0 && Probe.Cook == 0 && Tool.Containers == 0 && Probe.Register == 0;
	};
	{
		auto Probe = MakeShared<FProbe>();
		Probe->Failure = TEXT("PlanBase");
		auto Tool = MakeShared<FTool>();
		FHotUpdateBuildEntry Entry(Hooks(Probe, Tool));
		FHotUpdateBaseVersionBuilder Base;
		Base.OnBuildComplete.AddLambda([Probe](const FHotUpdateBaseVersionBuildResult& Result)
		{
			++Probe->Notifications;
			Probe->bNoOutput = IsInGameThread() && Result.bSuccess && Result.bNoChanges
				&& Result.ExecutablePath.IsEmpty() && Result.ResourceHashPath.IsEmpty();
		});
		FHotUpdateBaseVersionBuildConfig Request;
		Request.VersionString = TEXT("2.0.0");
		Request.bSynchronousMode = true;
		Entry.Base(Base, Request);
		TestTrue(TEXT("Base NoChanges: normal exit without a registered version"), StoppedAtAnalysis(*Probe, *Tool));
	}

	auto Probe = MakeShared<FProbe>();
	Probe->Failure = TEXT("PlanCustom");
	auto Tool = MakeShared<FTool>();
	auto Entry = MakeShared<FHotUpdateBuildEntry>(Hooks(Probe, Tool));
	auto Custom = MakeShared<FHotUpdateCustomPackageBuilder>();
	Custom->OnComplete.AddLambda([Probe](const FHotUpdateCustomPackageResult& Result)
	{
		++Probe->Notifications;
		Probe->bNoOutput = IsInGameThread() && Result.bSuccess && Result.bNoChanges
			&& Result.PatchUtocPath.IsEmpty() && Result.ManifestFilePath.IsEmpty();
	});
	FHotUpdateCustomPackageConfig Request;
	Request.PatchVersion = TEXT("2.1.0");
	Request.NonAssetFilePaths.Add(TEXT("fixture.txt"));
	Entry->Custom(*Custom, Request);
	AddCommand(new FUntilCommand([this, Entry, Custom, Probe, Tool, StoppedAtAnalysis]()
	{
		if (!Probe->Notifications) return false;
		TestTrue(TEXT("Custom NoChanges: no package or fallback"), StoppedAtAnalysis(*Probe, *Tool));
		return true;
	}, [this] { AddError(TEXT("Custom NoChanges timeout")); return true; }, 15.f));
	return true;
}
#endif
