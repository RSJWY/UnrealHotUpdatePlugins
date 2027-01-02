// Copyright czm. All Rights Reserved.

#include "Build/HotUpdateBuildPipeline.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Misc/AutomationTest.h"
#include "Misc/Optional.h"
#include "Tests/HotUpdatePipelineTestTrace.h"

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
	struct FRecorder : HotUpdatePipelineEvidence::FStepTrace
	{
		TSharedRef<FTool> Tool = MakeShared<FTool>();
		TArray<FHotUpdateBuildProgress> Progress;
		int32 Completions = 0;
		int32 Bodies = 0;
		int32 Registrations = 0;
		FGuid RunId;
		EStatus Final = EStatus::Failed;
		int32 InjectAt = INDEX_NONE;
		bool bInjectBeforeBody = false;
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
				const int32 Index = Calls.Num();
				Enter(Step, Context);
				if (Index == InjectAt && bInjectBeforeBody) return Injected;
				if (Index == 0)
				{
					RunId = Context.RunId;
					bSameContext = Context.Artifacts.AssetCount == 0 && !Context.Diff.IsSet();
					Context.Diff.Emplace().TargetVersion = Context.Request->TargetVersion;
					Context.RootBaseVersion = TEXT("root");
				}
				bSameContext &= Context.RunId == RunId && Context.Artifacts.AssetCount == Index
					&& !Cancellation.IsCancellationRequested();
				bValidMetadata &= Step.Input == Input && !Step.Output.IsNone() && !Step.StepId.IsNone();
				Input = Step.Output;
				++Context.Artifacts.AssetCount;
				++Bodies;
				// 完成处故障发生在替身产出后、交还结果前；没有真实发布或注册。
				if (Step.StepId == TEXT("CommitAndRegister")) ++Registrations;
				if (Index == InjectAt) return Injected;
				FHotUpdateStepResult Result;
				Result.Action = Work.IsEmpty() && Step.Role == ERole::Optional ? EAction::Skipped : EAction::Continue;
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

	static void CheckRetry(FAutomationTestBase& Test, const FRoute& Route, const FString& Project,
		const FHotUpdateBuildRequest& Request, const FGuid& Previous)
	{
		FRecorder Retry;
		const auto Next = FHotUpdateBuildPipeline(Request, Retry.Tool, EMode::Build, Retry.Callbacks(), Project).Run();
		Test.TestTrue(TEXT("同项目同输出立即重试，全新上下文，完成一次并释放"), Next.Status == EStatus::Succeeded
			&& Next.RunId != Previous && Next.Diagnostics.IsEmpty() && Retry.Calls == Route.Ids && Retry.bSameContext
			&& Retry.Completions == 1 && Retry.Final == Next.Status && Retry.Released()
			&& Retry.Registrations == int32(Route.Kind != EKind::Custom));
		Test.AddInfo(FString::Printf(TEXT("Retry previous=%s %s"), *Previous.ToString(), *Retry.Summary(Next, Retry.Completions)));
	}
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
			AddInfo(FString::Printf(TEXT("OrderedSteps preview=%d %s"), int32(bPreview), *Record.Summary(Result, Record.Completions)));
		}
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdatePipelineFailEachStep, "HotUpdate.Core.Pipeline.FailEachStep",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdatePipelineFailEachStep::RunTest(const FString&)
{
	using namespace HotUpdatePipelineTests;
	HotUpdatePipelineEvidence::FRoot Temp;
	if (!TestTrue(TEXT("独立临时根"), Temp.bOwned)) return false;
	int32 Cases = 0;
	for (const FRoute& Route : Routes)
	{
		FHotUpdateBuildRequest Request;
		Request.Kind = Route.Kind;
		Request.OutputRoot = Temp.Root / TEXT("Output");
		for (int32 Index = 0; Index < Route.Ids.Num(); ++Index)
		{
			for (const bool bStart : { true, false })
			{
				++Cases;
				FRecorder Record;
				Record.InjectAt = Index;
				Record.bInjectBeforeBody = bStart;
				Record.Injected.Action = EAction::Failed;
				Record.Injected.Diagnostics = {
					{ TEXT("FirstError"), EHotUpdateDiagnosticSeverity::Error, {}, {}, {}, {} },
					{ TEXT("LastInfo"), EHotUpdateDiagnosticSeverity::Info, {}, {}, {}, {} }
				};
				FHotUpdateBuildPipeline Run(Request, Record.Tool, EMode::Build, Record.Callbacks(), Temp.Root);
				const auto Failed = Run.Run();
				Run.Advance();
				TestTrue(*Route.Ids[Index].ToString(), Record.Calls == TArray<FName>(Route.Ids.GetData(), Index + 1)
					&& Record.Bodies == Index + int32(!bStart) && Record.Progress.Num() == Index + 1
					&& Run.IsFinished() && !Run.NextStep() && Record.Completions == 1 && Record.Final == EStatus::Failed
					&& Failed.Status == EStatus::Failed && !Failed.IsNormalExit() && Failed.Artifacts.AssetCount == 0
					&& Record.Released());
				TestTrue(TEXT("保留首错和后续提示"), Failed.Diagnostics.Num() == 2 && Failed.Diagnostics[0].Code == TEXT("FirstError")
					&& Failed.Diagnostics[0].Step == Route.Ids[Index] && Failed.Diagnostics[1].Code == TEXT("LastInfo"));
				AddInfo(FString::Printf(TEXT("FailEachStep phase=%s at=%s bodies=%d laterSteps=%d %s"),
					bStart ? TEXT("start") : TEXT("finish"), *Route.Ids[Index].ToString(), Record.Bodies,
					Record.Calls.Num() - Index - 1, *Record.Summary(Failed, Record.Completions)));
				CheckRetry(*this, Route, Temp.Root, Request, Failed.RunId);
			}
		}
	}
	TestEqual(TEXT("三条路径 26 步各两个断点"), Cases, 52);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdatePipelineCancelBeforeStep, "HotUpdate.Core.Pipeline.CancelBeforeStep",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdatePipelineCancelBeforeStep::RunTest(const FString&)
{
	using namespace HotUpdatePipelineTests;
	HotUpdatePipelineEvidence::FRoot Temp;
	if (!TestTrue(TEXT("独立临时根"), Temp.bOwned)) return false;
	const auto& Route = Routes[1];
	FHotUpdateBuildRequest Request;
	Request.Kind = EKind::Patch;
	Request.OutputRoot = Temp.Root / TEXT("Output");
	for (FName Target : { FName(TEXT("PlanPatch")), FName(TEXT("Cook")), FName(TEXT("WritePatchManifests")) })
	{
		const int32 Index = Route.Ids.IndexOfByKey(Target);
		if (!TestTrue(TEXT("取消点存在且前面已有步骤"), Index > 0)) return false;
		FRecorder Record;
		auto Hooks = Record.Callbacks();
		TOptional<FHotUpdateBuildCancellation> Handle;
		bool bAccepted = false;
		Hooks.OnProgress = [&](FHotUpdateBuildProgress Event)
		{
			if (Event.StepId == Target) bAccepted = Event.bCanCancel && Handle->RequestCancel();
		};
		FHotUpdateBuildPipeline Run(Request, Record.Tool, EMode::Build, MoveTemp(Hooks), Temp.Root);
		Handle.Emplace(Run.GetCancellation());
		const auto Result = Run.Run();
		Run.Advance();
		TestTrue(*Target.ToString(), bAccepted && Result.Status == EStatus::Cancelled && !Result.IsNormalExit()
			&& Result.Diagnostics.IsEmpty() && Record.Final == Result.Status && Record.Completions == 1
			&& Record.Calls == TArray<FName>(Route.Ids.GetData(), Index) && Record.Registrations == 0 && Record.Released());
		AddInfo(FString::Printf(TEXT("CancelBeforeStep at=%s accepted=%d registrations=%d %s"), *Target.ToString(),
			int32(bAccepted), Record.Registrations, *Record.Summary(Result, Record.Completions)));
		CheckRetry(*this, Route, Temp.Root, Request, Result.RunId);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdatePipelineTerminals, "HotUpdate.Core.Pipeline.Terminals",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdatePipelineTerminals::RunTest(const FString&)
{
	using namespace HotUpdatePipelineTests;
	HotUpdatePipelineEvidence::FRoot Temp;
	if (!TestTrue(TEXT("独立临时根"), Temp.bOwned)) return false;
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
		const auto Result = FHotUpdateBuildPipeline(Request, Record.Tool, EMode::Build, Record.Callbacks(), Temp.Root).Run();
		TestTrue(*Patch[Index].ToString(), Result.Status == Expected && Record.Final == Expected && Record.Completions == 1
			&& Record.Calls == TArray<FName>(Patch.GetData(), Index + 1) && Result.IsNormalExit() == (Expected == EStatus::NoChanges)
			&& Record.Released());
		if (Expected == EStatus::NoChanges || Expected == EStatus::Blocked)
		{
			TestTrue(TEXT("分析早停不进入工具或注册步骤"), Record.Tool->Calls == 0 && Record.Registrations == 0);
			AddInfo(FString::Printf(TEXT("AnalysisStop tools=%d registrations=%d %s"), Record.Tool->Calls,
				Record.Registrations, *Record.Summary(Result, Record.Completions)));
			CheckRetry(*this, Routes[1], Temp.Root, Request, Result.RunId);
		}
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
