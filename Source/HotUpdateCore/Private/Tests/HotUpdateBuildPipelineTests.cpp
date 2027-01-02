// Copyright czm. All Rights Reserved.

#include "Build/HotUpdateBuildPipeline.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Misc/AutomationTest.h"
#include "Misc/Optional.h"

namespace HotUpdatePipelineTests
{
	using EKind = EHotUpdateBuildKind;
	using EMode = EHotUpdateRunMode;
	using EStatus = EHotUpdateBuildStatus;
	using EAction = EHotUpdateStepAction;
	using ERole = EHotUpdateStepRole;

	struct FRoute
	{
		EKind Kind;
		TArray<FName> Ids;
	};

	// 独立于生产表的顺序对照。预览只到计划，不做复核、工具调用或提交。
	static const FRoute Routes[] = {
		{ EKind::Base, { TEXT("ValidateBase"), TEXT("PlanBase"), TEXT("StageAndRunUAT"),
			TEXT("VerifyBaseStage"), TEXT("WriteBaseManifests"), TEXT("ValidateRelease"), TEXT("CommitAndRegister") } },
		{ EKind::Patch, { TEXT("ResolvePatchBaseline"), TEXT("PlanPatch"), TEXT("RevalidatePatch"),
			TEXT("Compile"), TEXT("Cook"), TEXT("VerifyCook"), TEXT("BuildAndVerifyContainers"),
			TEXT("WritePatchManifests"), TEXT("ValidateRelease"), TEXT("CommitAndRegister") } },
		{ EKind::Custom, { TEXT("ValidateCustom"), TEXT("PlanCustom"), TEXT("Compile"), TEXT("Cook"),
			TEXT("VerifyCook"), TEXT("BuildAndVerifyContainers"), TEXT("WriteCustomReport"),
			TEXT("ValidateCustomOutput"), TEXT("CommitCustom") } }
	};

	struct FTool final : IHotUpdateContainerTool
	{
		int32 Calls = 0;
		virtual FHotUpdateContainerToolResult Build(const FHotUpdateContainerToolInput&) override
		{
			++Calls;
			return {};
		}
	};

	// 只用于本文件的同步/手动单步测试，不跨线程保存测试栈引用。
	struct FRecorder
	{
		TSharedRef<FTool> Tool = MakeShared<FTool>();
		TArray<FName> Calls;
		TArray<FHotUpdateBuildProgress> Progress;
		int32 Completions = 0;
		FGuid RunId;
		EStatus Final = EStatus::Failed;
		int32 InjectAt = INDEX_NONE;
		FHotUpdateStepResult Injected;
		bool bSameContext = true;
		bool bValidMetadata = true;
		FName Input = TEXT("Request");

		FHotUpdatePipelineCallbacks Callbacks()
		{
			FHotUpdatePipelineCallbacks Hooks;
			Hooks.Execute = [this](const FHotUpdateBuildStep& Step, FHotUpdateBuildContext& Context,
				const FHotUpdateBuildCancellation& Cancellation)
			{
				if (Calls.IsEmpty())
				{
					RunId = Context.RunId;
					bSameContext = Context.Artifacts.AssetCount == 0 && !Context.Diff.IsSet();
					Context.Diff.Emplace().TargetVersion = Context.Request->TargetVersion;
					Context.RootBaseVersion = TEXT("root");
				}
				bSameContext &= Context.RunId == RunId && Context.Artifacts.AssetCount == Calls.Num()
					&& !Cancellation.IsCancellationRequested();
				bValidMetadata &= Step.Input == Input && !Step.Output.IsNone() && !Step.StepId.IsNone();
				Input = Step.Output;
				++Context.Artifacts.AssetCount;
				if (Calls.Add(Step.StepId) == InjectAt)
				{
					return Injected;
				}
				FHotUpdateStepResult Result;
				Result.Action = Step.Role == ERole::Optional ? EAction::Skipped : EAction::Continue;
				Result.bCommitted = Step.Role == ERole::Commit;
				return Result;
			};
			Hooks.OnProgress = [this](FHotUpdateBuildProgress Snapshot)
			{
				Progress.Add(Snapshot);
				Snapshot.StepId = NAME_None;
			};
			Hooks.OnComplete = [this](const FHotUpdateBuildOutcome& Outcome)
			{
				++Completions;
				Final = Outcome.Status;
			};
			return Hooks;
		}
	};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdatePipelineOrderedSteps, "HotUpdate.Core.Pipeline.OrderedSteps",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdatePipelineOrderedSteps::RunTest(const FString&)
{
	using namespace HotUpdatePipelineTests;
	for (const FRoute& Route : Routes)
	{
		for (const EMode Mode : { EMode::InMemoryTest, EMode::Preview })
		{
			FRecorder Record;
			FHotUpdateBuildRequest Request;
			Request.Kind = Route.Kind;
			Request.TargetVersion = TEXT("target");
			Request.ParentVersion = TEXT("parent");
			FHotUpdateBuildPipeline Run(Request, Record.Tool, Mode, Record.Callbacks());
			Request.TargetVersion = TEXT("changed");
			const auto Result = Run.Run();
			const bool bPreview = Mode == EMode::Preview;
			const auto Expected = bPreview ? EStatus::Ready : EStatus::Succeeded;
			const int32 Count = bPreview ? 2 : Route.Ids.Num();
			TestTrue(TEXT("独立步骤顺序"), Record.Calls == TArray<FName>(Route.Ids.GetData(), Count));
			TestTrue(TEXT("输入输出衔接，单轮上下文复用"), Record.bValidMetadata && Record.bSameContext);
			TestTrue(TEXT("预览 Ready 不等于已提交"), Result.Status == Expected && Record.Final == Expected
				&& Result.IsNormalExit() && Result.Artifacts.AssetCount == (bPreview ? 0 : Count));
			TestTrue(TEXT("冻结请求和三种版本身份"), Result.Kind == Route.Kind && Result.TargetVersion == TEXT("target")
				&& Result.Diff.TargetVersion == TEXT("target") && Result.ParentVersion == TEXT("parent")
				&& Result.RootBaseVersion == TEXT("root"));
			TestTrue(TEXT("单次完成，步骤耗时和进度一一对应"), Record.Completions == 1 && Result.RunId.IsValid()
				&& Result.RunId == Record.RunId && Record.Progress.Num() == Count && Result.StepDurations.Num() == Count);
			for (int32 Index = 0; Index < Count && Record.Progress.IsValidIndex(Index); ++Index)
			{
				const auto& Item = Record.Progress[Index];
				TestTrue(TEXT("进度是当前步骤的副本"), Item.StepId == Route.Ids[Index] && Item.RunId == Result.RunId
					&& Item.Current == Index + 1 && Item.Total == Count && !Item.Message.IsEmpty()
					&& Item.bCanCancel == (bPreview || Index + 1 < Count) && Result.StepDurations.Contains(Item.StepId));
			}
			TestEqual(TEXT("不调用真实工具"), Record.Tool->Calls, 0);
		}
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdatePipelineFailEachStep, "HotUpdate.Core.Pipeline.FailEachStep",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdatePipelineFailEachStep::RunTest(const FString&)
{
	using namespace HotUpdatePipelineTests;
	for (const FRoute& Route : Routes)
	{
		FHotUpdateBuildRequest Request;
		Request.Kind = Route.Kind;
		for (int32 Index = 0; Index < Route.Ids.Num(); ++Index)
		{
			FRecorder Record;
			Record.InjectAt = Index;
			Record.Injected.Action = EAction::Failed;
			Record.Injected.Diagnostics = {
				{ TEXT("FirstError"), EHotUpdateDiagnosticSeverity::Error, {}, {}, {}, {} },
				{ TEXT("LastInfo"), EHotUpdateDiagnosticSeverity::Info, {}, {}, {}, {} }
			};
			FHotUpdateBuildPipeline Run(Request, Record.Tool, EMode::InMemoryTest, Record.Callbacks());
			const auto Failed = Run.Run();
			Run.Advance();
			TestTrue(*Route.Ids[Index].ToString(), Record.Calls == TArray<FName>(Route.Ids.GetData(), Index + 1)
				&& Run.IsFinished() && !Run.NextStep() && Record.Completions == 1 && Record.Final == EStatus::Failed
				&& Failed.Status == EStatus::Failed && !Failed.IsNormalExit() && Failed.Artifacts.AssetCount == 0);
			TestTrue(TEXT("保留首错和后续提示"), Failed.Diagnostics.Num() == 2 && Failed.Diagnostics[0].Code == TEXT("FirstError")
				&& Failed.Diagnostics[0].Step == Route.Ids[Index] && Failed.Diagnostics[1].Code == TEXT("LastInfo"));
			FRecorder Retry;
			const auto Next = FHotUpdateBuildPipeline(Request, Retry.Tool, EMode::InMemoryTest, Retry.Callbacks()).Run();
			TestTrue(TEXT("重试从全新上下文开始"), Next.Status == EStatus::Succeeded && Next.RunId != Failed.RunId
				&& Next.Diagnostics.IsEmpty() && Retry.Calls == Route.Ids && Retry.bSameContext && Retry.Completions == 1);
		}
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdatePipelineTerminals, "HotUpdate.Core.Pipeline.Terminals",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdatePipelineTerminals::RunTest(const FString&)
{
	using namespace HotUpdatePipelineTests;
	FHotUpdateBuildRequest Request;
	Request.Kind = EKind::Patch;
	const auto& Patch = Routes[1].Ids;
	const auto CheckStop = [&](int32 Index, EAction Action, EStatus Expected, bool bError = false, bool bCommitted = false)
	{
		FRecorder Record;
		Record.InjectAt = Index;
		Record.Injected.Action = Action;
		Record.Injected.bCommitted = bCommitted;
		if (bError)
		{
			Record.Injected.Diagnostics.Add({ TEXT("IncompleteScan"), EHotUpdateDiagnosticSeverity::Error, {}, {}, {}, {} });
		}
		const auto Result = FHotUpdateBuildPipeline(Request, Record.Tool, EMode::InMemoryTest, Record.Callbacks()).Run();
		TestTrue(*Patch[Index].ToString(), Result.Status == Expected && Record.Final == Expected && Record.Completions == 1
			&& Record.Calls == TArray<FName>(Patch.GetData(), Index + 1) && Result.IsNormalExit() == (Expected == EStatus::NoChanges));
	};
	CheckStop(1, EAction::StopNoChanges, EStatus::NoChanges);
	CheckStop(1, EAction::Blocked, EStatus::Blocked, true);
	CheckStop(1, EAction::Cancelled, EStatus::Cancelled);
	CheckStop(1, EAction::StopNoChanges, EStatus::Failed, true);
	CheckStop(1, EAction::Continue, EStatus::Failed, true);
	CheckStop(1, EAction::Continue, EStatus::Failed, false, true);
	CheckStop(1, EAction::Skipped, EStatus::Failed);
	CheckStop(Patch.Num() - 1, EAction::Skipped, EStatus::Failed);
	CheckStop(Patch.Num() - 1, EAction::Continue, EStatus::Failed);
	CheckStop(Patch.Num() - 1, EAction::StopNoChanges, EStatus::Failed);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdatePipelineRunIsolation, "HotUpdate.Core.Pipeline.RunIsolation",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdatePipelineRunIsolation::RunTest(const FString&)
{
	using namespace HotUpdatePipelineTests;
	FHotUpdateBuildRequest Request;
	FRecorder First, Second;
	FHotUpdateBuildPipeline A(Request, First.Tool, EMode::InMemoryTest, First.Callbacks());
	FHotUpdateBuildPipeline B(Request, Second.Tool, EMode::Preview, Second.Callbacks());
	const auto Handle = A.GetCancellation();
	TestTrue(TEXT("分段前可读所需线程"), A.NextStep() && A.NextStep()->Thread == EHotUpdateStepThread::GameThread);
	A.Advance();
	B.Advance();
	TestTrue(TEXT("单步不提前结束"), !A.GetOutcome() && !B.GetOutcome() && First.Calls.Num() == 1
		&& Second.Calls.Num() == 1 && B.NextStep() && B.NextStep()->Thread == EHotUpdateStepThread::Worker);
	TestTrue(TEXT("接受本轮取消"), Handle.RequestCancel());
	const auto Cancelled = A.Run();
	const auto Preview = B.Run();
	TestTrue(TEXT("取消只影响指定 RunId"), Cancelled.Status == EStatus::Cancelled && First.Calls.Num() == 1
		&& Preview.Status == EStatus::Ready && Second.Calls.Num() == 2 && Preview.RunId != Cancelled.RunId
		&& First.Completions == 1 && Second.Completions == 1 && A.GetOutcome() && B.GetOutcome()
		&& A.GetOutcome()->RunId == Cancelled.RunId && B.GetOutcome()->RunId == Preview.RunId);

	FRecorder Early;
	auto EarlyHooks = Early.Callbacks();
	TOptional<FHotUpdateBuildCancellation> EarlyHandle;
	EarlyHooks.OnProgress = [&EarlyHandle](FHotUpdateBuildProgress) { EarlyHandle->RequestCancel(); };
	FHotUpdateBuildPipeline BeforeStep(Request, Early.Tool, EMode::InMemoryTest, MoveTemp(EarlyHooks));
	EarlyHandle.Emplace(BeforeStep.GetCancellation());
	TestTrue(TEXT("进度回调取消后不得再进入业务步骤"), BeforeStep.Run().Status == EStatus::Cancelled
		&& Early.Calls.IsEmpty() && Early.Completions == 1);

	const auto CheckRejected = [&](EKind Kind, EMode Mode, bool bMissingHandler, FName Code)
	{
		FRecorder Invalid;
		auto Hooks = Invalid.Callbacks();
		if (bMissingHandler) Hooks.Execute = nullptr;
		Request.Kind = Kind;
		FHotUpdateBuildPipeline Run(Request, Invalid.Tool, Mode, MoveTemp(Hooks));
		const auto Result = Run.Run();
		Run.Run();
		TestTrue(TEXT("启动失败也仅通知一次"), Invalid.Completions == 1 && Invalid.Calls.IsEmpty()
			&& Result.Status == EStatus::Failed && Result.RunId.IsValid() && !Result.Diagnostics.IsEmpty()
			&& Result.Diagnostics[0].Code == Code);
	};
	CheckRejected(static_cast<EKind>(255), EMode::InMemoryTest, false, TEXT("InvalidBuildKind"));
	CheckRejected(EKind::Base, static_cast<EMode>(255), false, TEXT("InvalidRunMode"));
	CheckRejected(EKind::Base, EMode::InMemoryTest, true, TEXT("MissingStepHandler"));
	return true;
}

#endif
