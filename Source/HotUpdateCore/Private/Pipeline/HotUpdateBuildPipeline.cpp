// Copyright czm. All Rights Reserved.

#include "Build/HotUpdateBuildPipeline.h"

#include "HAL/PlatformTime.h"
#include "Math/UnrealMathUtility.h"
#include "Pipeline/HotUpdateBuildWorkspace.h"
#include "Templates/UnrealTemplate.h"

namespace HotUpdatePipeline
{
	using EThread = EHotUpdateStepThread;
	using ERole = EHotUpdateStepRole;
	using EAction = EHotUpdateStepAction;
	using EStatus = EHotUpdateBuildStatus;

	// 首步在游戏线程校验并冻结所需的项目输入。分析及后续工具只使用本轮数据。
	static const FHotUpdateBuildStep Base[] = {
		{ TEXT("ValidateBase"), EThread::GameThread, TEXT("Request"), TEXT("BaseInputs") },
		{ TEXT("PlanBase"), EThread::Worker, TEXT("BaseInputs"), TEXT("AuditedChunkPlan"), ERole::Analysis },
		{ TEXT("StageAndRunUAT"), EThread::Worker, TEXT("AuditedChunkPlan"), TEXT("BaseStage") },
		{ TEXT("VerifyBaseStage"), EThread::Worker, TEXT("BaseStage"), TEXT("VerifiedBase") },
		{ TEXT("WriteBaseManifests"), EThread::Worker, TEXT("VerifiedBase"), TEXT("Release") },
		{ TEXT("ValidateRelease"), EThread::Worker, TEXT("Release"), TEXT("VerifiedRelease") },
		{ TEXT("CommitAndRegister"), EThread::GameThread, TEXT("VerifiedRelease"), TEXT("RegisteredVersion"), ERole::Commit }
	};

	// 可选的编译和 Cook 即使跳过也不能跳过输入复核和产物核验。
	static const FHotUpdateBuildStep Patch[] = {
		{ TEXT("ResolvePatchBaseline"), EThread::GameThread, TEXT("Request"), TEXT("PatchInputs") },
		{ TEXT("PlanPatch"), EThread::Worker, TEXT("PatchInputs"), TEXT("PatchPlan"), ERole::Analysis },
		{ TEXT("RevalidatePatch"), EThread::GameThread, TEXT("PatchPlan"), TEXT("BuildPlan") },
		{ TEXT("Compile"), EThread::Worker, TEXT("BuildPlan"), TEXT("CookPlan"), ERole::Optional },
		{ TEXT("Cook"), EThread::Worker, TEXT("CookPlan"), TEXT("CookInputs"), ERole::Optional },
		{ TEXT("VerifyCook"), EThread::Worker, TEXT("CookInputs"), TEXT("ContainerInputs") },
		{ TEXT("BuildAndVerifyContainers"), EThread::Worker, TEXT("ContainerInputs"), TEXT("VerifiedContainers") },
		{ TEXT("WritePatchManifests"), EThread::Worker, TEXT("VerifiedContainers"), TEXT("Release") },
		{ TEXT("ValidateRelease"), EThread::Worker, TEXT("Release"), TEXT("VerifiedRelease") },
		{ TEXT("CommitAndRegister"), EThread::GameThread, TEXT("VerifiedRelease"), TEXT("RegisteredVersion"), ERole::Commit }
	};

	static const FHotUpdateBuildStep Custom[] = {
		{ TEXT("ValidateCustom"), EThread::GameThread, TEXT("Request"), TEXT("CustomSelection") },
		{ TEXT("PlanCustom"), EThread::Worker, TEXT("CustomSelection"), TEXT("BuildPlan"), ERole::Analysis },
		{ TEXT("Compile"), EThread::Worker, TEXT("BuildPlan"), TEXT("CookPlan"), ERole::Optional },
		{ TEXT("Cook"), EThread::Worker, TEXT("CookPlan"), TEXT("CookInputs"), ERole::Optional },
		{ TEXT("VerifyCook"), EThread::Worker, TEXT("CookInputs"), TEXT("ContainerInputs") },
		{ TEXT("BuildAndVerifyContainers"), EThread::Worker, TEXT("ContainerInputs"), TEXT("VerifiedContainers") },
		{ TEXT("WriteCustomReport"), EThread::Worker, TEXT("VerifiedContainers"), TEXT("CustomOutput") },
		{ TEXT("ValidateCustomOutput"), EThread::Worker, TEXT("CustomOutput"), TEXT("VerifiedCustomOutput") },
		{ TEXT("CommitCustom"), EThread::Worker, TEXT("VerifiedCustomOutput"), TEXT("CustomPackage"), ERole::Commit }
	};

	static TConstArrayView<FHotUpdateBuildStep> SelectSteps(EHotUpdateBuildKind Kind)
	{
		switch (Kind)
		{
		case EHotUpdateBuildKind::Base: return Base;
		case EHotUpdateBuildKind::Patch: return Patch;
		case EHotUpdateBuildKind::Custom: return Custom;
		default: return {};
		}
	}
}

bool FHotUpdateBuildCancellation::RequestCancel() const
{
	EState Expected = EState::Open;
	return State->compare_exchange_strong(Expected, EState::Requested);
}

bool FHotUpdateBuildCancellation::IsCancellationRequested() const
{
	return State->load() == EState::Requested;
}

bool FHotUpdateBuildCancellation::Close() const
{
	EState Expected = EState::Open;
	return State->compare_exchange_strong(Expected, EState::Closed) || Expected == EState::Closed;
}

FHotUpdateBuildPipeline::FHotUpdateBuildPipeline(FHotUpdateBuildRequest Request, TSharedRef<IHotUpdateContainerTool> Tool,
	EHotUpdateRunMode InMode, FHotUpdatePipelineCallbacks Callbacks, FString ProjectRoot)
	: Context(MakeShared<FHotUpdateBuildRequest>(MoveTemp(Request)), MoveTemp(Tool))
	, Hooks(MoveTemp(Callbacks))
	, Steps(HotUpdatePipeline::SelectSteps(Context.Request->Kind))
	, Mode(InMode)
{
	if (Mode == EHotUpdateRunMode::Preview)
	{
		Steps = Steps.Left(2);
	}
	else if (Mode == EHotUpdateRunMode::Build)
	{
		Workspace = MakeUnique<FHotUpdateBuildWorkspace>(MoveTemp(ProjectRoot));
	}
	Outcome.RunId = Context.RunId;
	Outcome.Kind = Context.Request->Kind;
	Outcome.Platform = Context.Request->Platform;
	Outcome.TargetVersion = Context.Request->TargetVersion;
	Outcome.ParentVersion = Context.Request->ParentVersion;
}

FHotUpdateBuildPipeline::~FHotUpdateBuildPipeline() = default;

bool FHotUpdateBuildPipeline::PrepareWorkspace()
{
	if (!Workspace || Context.Workspace) return true;
	if (!Workspace->Acquire(Context, Outcome.Diagnostics))
	{
		const bool bBusy = Outcome.Diagnostics.Last().Code == TEXT("Busy");
		return Finish(bBusy ? EHotUpdateBuildStatus::Blocked : EHotUpdateBuildStatus::Failed);
	}
	Context.Workspace = Workspace.Get();
	return true;
}

const FHotUpdateBuildStep* FHotUpdateBuildPipeline::NextStep() const
{
	return !bFinished && Steps.IsValidIndex(Index) ? &Steps[Index] : nullptr;
}

FHotUpdateBuildOutcome FHotUpdateBuildPipeline::Run()
{
	while (Advance())
	{
	}
	return Outcome;
}

bool FHotUpdateBuildPipeline::Advance()
{
	using namespace HotUpdatePipeline;
	if (bFinished || bAdvancing)
	{
		return false;
	}
	TGuardValue<bool> Guard(bAdvancing, true);
	if (Mode != EHotUpdateRunMode::Build && Mode != EHotUpdateRunMode::Preview
#if WITH_DEV_AUTOMATION_TESTS
		&& Mode != EHotUpdateRunMode::InMemoryTest
#endif
	)
	{
		return Fail(TEXT("InvalidRunMode"), TEXT("执行模式无效。"));
	}
	if (!Hooks.Execute)
	{
		return Fail(TEXT("MissingStepHandler"), TEXT("未提供构建步骤实现。"));
	}
	const FHotUpdateBuildStep* Step = NextStep();
	if (!Step)
	{
		return Fail(TEXT("InvalidBuildKind"), TEXT("没有对应的构建步骤表。"));
	}

	// 提交和取消竞争同一扇门。进入不可中断区后，晚到取消不能推翻提交结果。
	const bool bCommit = Step->Role == ERole::Commit;
	if (Cancellation.IsCancellationRequested() || (bCommit && !Cancellation.Close()))
	{
		return Finish(EStatus::Cancelled);
	}
	if (!PrepareWorkspace()) return false;
	if (Cancellation.IsCancellationRequested()) return Finish(EStatus::Cancelled);
	if (Hooks.OnProgress)
	{
		Hooks.OnProgress({ Context.RunId, Step->StepId, Index + 1, Steps.Num(), Step->StepId.ToString(), !bCommit });
	}
	if (Cancellation.IsCancellationRequested())
	{
		return Finish(EStatus::Cancelled);
	}

	if (Hooks.OnProgress)
	{
		Context.ReportItems = [this, Step, bCommit, Last = 0, Count = 0](int32 Current, int32 Total,
			const FString& Message) mutable
		{
			// 第一个有效总量固定本阶段的刻度；迟到的旧计数不能让进度倒退。
			if (Count == 0 && Total > 0) Count = Total;
			if (Count > 0 && (Total != Count || Current < Last)) return;
			Last = FMath::Clamp(Current, 0, Count);
			Hooks.OnProgress({ Context.RunId, Step->StepId, Last, Count,
				Message.IsEmpty() ? Step->StepId.ToString() : Message, !bCommit, true });
		};
	}
	const double Start = FPlatformTime::Seconds();
	Context.bInCommitStep = bCommit;
	FHotUpdateStepResult Result = Hooks.Execute(*Step, Context, Cancellation);
	Context.bInCommitStep = false;
	Context.ReportItems = nullptr;
	Outcome.StepDurations.Add(Step->StepId, FTimespan::FromSeconds(FPlatformTime::Seconds() - Start));
	bool bError = false;
	for (auto& Diagnostic : Result.Diagnostics)
	{
		if (Diagnostic.Step.IsNone()) Diagnostic.Step = Step->StepId;
		bError |= Diagnostic.Severity == EHotUpdateDiagnosticSeverity::Error;
		Outcome.Diagnostics.Add(MoveTemp(Diagnostic));
	}
	switch (Result.Action)
	{
	case EAction::Failed: return Finish(EStatus::Failed);
	case EAction::Blocked: return Finish(EStatus::Blocked);
	case EAction::Cancelled:
		if (bCommit) return Fail(TEXT("InvalidCommitResult"), TEXT("提交开始后必须返回提交或恢复结果。"));
		return Finish(bError ? EStatus::Failed : EStatus::Cancelled);
	case EAction::Continue:
	case EAction::Skipped:
	case EAction::StopNoChanges:
		break;
	default: return Fail(TEXT("InvalidStepAction"), TEXT("未知的步骤返回值。"));
	}
	if (bError)
	{
		return Finish(EStatus::Failed);
	}
	if (bCommit != Result.bCommitted || (bCommit && Result.Action != EAction::Continue))
	{
		return Fail(TEXT("InvalidCommitResult"), TEXT("缺少提交确认或在非提交步骤报告了提交。"));
	}
	if (bCommit)
	{
		return Finish(EStatus::Succeeded);
	}
	if (Cancellation.IsCancellationRequested())
	{
		return Finish(EStatus::Cancelled);
	}
	if (Result.Action == EAction::Skipped && Step->Role != ERole::Optional)
	{
		return Fail(TEXT("RequiredStepSkipped"), TEXT("不可跳过必需步骤。"));
	}
	if (Result.Action == EAction::StopNoChanges)
	{
		return Step->Role == ERole::Analysis ? Finish(EStatus::NoChanges)
			: Fail(TEXT("UnexpectedNoChanges"), TEXT("只有分析步骤可以判定无变化。"));
	}
	if (Mode == EHotUpdateRunMode::Preview && Step->Role == ERole::Analysis)
	{
		return Finish(EStatus::Ready);
	}
	if (Index + 1 == Steps.Num())
	{
		return Fail(TEXT("IncompletePipeline"), TEXT("步骤耗尽但没有有效的预览或提交结果。"));
	}
	++Index;
	return true;
}

bool FHotUpdateBuildPipeline::Fail(FName Code, const TCHAR* Message)
{
	const auto* Step = NextStep();
	Outcome.Diagnostics.Add({ Code, EHotUpdateDiagnosticSeverity::Error, Step ? Step->StepId : FName(TEXT("Pipeline")),
		{}, Message, TEXT("检查构建请求与步骤实现。") });
	return Finish(EHotUpdateBuildStatus::Failed);
}

bool FHotUpdateBuildPipeline::Finish(EHotUpdateBuildStatus Status)
{
	using EStatus = EHotUpdateBuildStatus;
	if (bFinished) return false;
	if (!Cancellation.Close() && (Status == EStatus::Ready || Status == EStatus::NoChanges))
	{
		Status = EStatus::Cancelled;
	}
	Outcome.Status = Status;
	Outcome.RootBaseVersion = MoveTemp(Context.RootBaseVersion);
	Outcome.Plan = MoveTemp(Context.Plan);
	if (Context.Diff.IsSet()) Outcome.Diff = MoveTemp(Context.Diff.GetValue());
	if (Status == EStatus::Succeeded) Outcome.Artifacts = MoveTemp(Context.Artifacts);
	if (Workspace)
	{
		Context.Workspace = nullptr;
		Workspace->Release(Outcome.Diagnostics);
		Workspace.Reset();
	}
	bFinished = true;
	auto Complete = MoveTemp(Hooks.OnComplete);
	Hooks = {};
	if (Complete) Complete(Outcome);
	return false;
}
