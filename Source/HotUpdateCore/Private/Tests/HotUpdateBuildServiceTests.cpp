// Copyright czm. All Rights Reserved.

#include "Build/HotUpdateBuildService.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "CoreGlobals.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "Misc/AutomationTest.h"
#include "Planning/PatchPlan.h"

namespace HotUpdateBuildServiceTests
{
	using EKind = EHotUpdateBuildKind;
	using EMode = EHotUpdateRunMode;
	using EStatus = EHotUpdateBuildStatus;
	using ERole = EHotUpdateStepRole;
	using EAction = EHotUpdateStepAction;

	struct FTool final : IHotUpdateContainerTool
	{
		virtual FHotUpdateContainerToolResult Build(const FHotUpdateContainerToolInput&) override { return {}; }
	};

	// 只有步骤写 Calls / Threads，GT 在任务回收后再读。订阅回调只写下方 GT 字段。
	struct FTrace
	{
		TArray<FName> Calls;
		FString Threads;
		bool bCorrectThreads = true;

		TArray<FHotUpdateBuildProgress> Events;
		bool bDeliveredOnGT = true;
		int32 Completions = 0;
		FGuid CompletedRun;
	};

	static TSharedRef<FHotUpdateBuildSubscription> Subscribe(TSharedRef<FTrace> Trace)
	{
		auto Panel = MakeShared<FHotUpdateBuildSubscription>();
		Panel->OnProgress = [Trace](FHotUpdateBuildProgress Event)
		{
			Trace->bDeliveredOnGT &= IsInGameThread() && !Trace->Completions;
			Trace->Events.Add(MoveTemp(Event));
		};
		Panel->OnComplete = [Trace](const FHotUpdateBuildOutcome& Outcome)
		{
			Trace->bDeliveredOnGT &= IsInGameThread();
			++Trace->Completions;
			Trace->CompletedRun = Outcome.RunId;
		};
		return Panel;
	}

	static FHotUpdatePipelineCallbacks::FExecute Steps(TSharedRef<FTrace> Trace, bool bSync, bool bFail = false)
	{
		return [Trace, bSync, bFail](const FHotUpdateBuildStep& Step, FHotUpdateBuildContext& Context,
			const FHotUpdateBuildCancellation&)
		{
			Trace->Calls.Add(Step.StepId);
			Trace->Threads += IsInGameThread() ? TEXT("G") : TEXT("W");
			Trace->bCorrectThreads &= IsInGameThread() == (bSync || Step.Thread == EHotUpdateStepThread::GameThread);
			if (Step.Role == ERole::Analysis)
			{
				auto Plan = MakeShared<FHotUpdatePatchPlan>();
				Plan->Identity.TargetVersion = Context.Request->TargetVersion;
				Plan->FilesToPack.Add(Context.Request->TargetVersion + TEXT(".json"));
				Context.Plan = Plan;
				Context.Diff.Emplace().TargetVersion = Context.Request->TargetVersion;
			}
			FHotUpdateStepResult Result;
			if (bFail && Step.StepId == TEXT("Cook"))
			{
				Result.Diagnostics.Add({ TEXT("InjectedCookFailure"), EHotUpdateDiagnosticSeverity::Error, {}, {}, {}, {} });
				return Result;
			}
			++Context.Artifacts.AssetCount;
			Result.Action = EAction::Continue;
			Result.bCommitted = Step.Role == ERole::Commit;
			return Result;
		};
	}

	static FUntilCommand* Until(TFunction<bool()> Check)
	{
		return new FUntilCommand(MoveTemp(Check), []()
		{
			FAutomationTestFramework::Get().GetCurrentTest()->AddError(TEXT("等待构建服务推进超时"));
			return true;
		}, 15.0f);
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateServiceParity, "HotUpdate.Core.Pipeline.SyncAsyncParity",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateServiceParity::RunTest(const FString&)
{
	using namespace HotUpdateBuildServiceTests;
	for (const auto Kind : { EKind::Base, EKind::Patch, EKind::Custom })
	{
		for (bool bFail : { false, true })
		{
			if (bFail && Kind != EKind::Patch) continue;
			FHotUpdateBuildRequest Request;
			Request.Kind = Kind;
			Request.TargetVersion = TEXT("1.2.3");
			auto Sync = MakeShared<FTrace>();
			FHotUpdateBuildPipeline Stack(Request, MakeShared<FTool>(), EMode::InMemoryTest, { Steps(Sync, true, bFail), {}, {} });
			const auto Expected = Stack.Run();
			auto Service = MakeShared<FHotUpdateBuildService>();
			auto AsyncTrace = MakeShared<FTrace>();
			auto Panel = Subscribe(AsyncTrace);
			auto Handle = Service->Start(Request, MakeShared<FTool>(), EMode::InMemoryTest, Steps(AsyncTrace, false, bFail), Panel);
			Request.TargetVersion = TEXT("modified");
			TestFalse(TEXT("启动后分帧推进"), Handle->Outcome.IsSet());
			AddCommand(Until([this, Service, Panel, Handle, Sync, AsyncTrace, Expected, bFail]()
			{
				if (!Service->IsIdle()) return false;
				if (!TestTrue(TEXT("任务结束后句柄仍可读取结果"), Handle->Outcome.IsSet())) return true;
				const auto& Result = Handle->Outcome.GetValue();
				TestTrue(TEXT("同步栈对象与异步步骤顺序相同，按声明切换线程"),
					Sync->Calls == AsyncTrace->Calls && Sync->bCorrectThreads && AsyncTrace->bCorrectThreads
					&& AsyncTrace->Threads.Contains(TEXT("W")) && AsyncTrace->Threads.StartsWith(TEXT("G")));
				TestTrue(TEXT("冻结请求、计划、差异和产物一致"), Expected.Plan && Result.Plan
					&& Expected.Plan->Identity.TargetVersion == Result.Plan->Identity.TargetVersion
					&& Expected.Plan->FilesToPack == Result.Plan->FilesToPack && Expected.Diff.TargetVersion == Result.Diff.TargetVersion
					&& Expected.Artifacts.AssetCount == Result.Artifacts.AssetCount && Result.TargetVersion == TEXT("1.2.3"));
				TestTrue(TEXT("终态与诊断相同"), Result.Status == Expected.Status
					&& Result.Status == (bFail ? EStatus::Failed : EStatus::Succeeded)
					&& Result.Diagnostics.Num() == Expected.Diagnostics.Num()
					&& (!bFail || (Result.Diagnostics.Num() == 1 && Result.Diagnostics[0].Code == Expected.Diagnostics[0].Code
						&& Result.Diagnostics[0].Step == TEXT("Cook"))));
				TestTrue(TEXT("GT 进度后仅一次完成"), AsyncTrace->bDeliveredOnGT && AsyncTrace->Completions == 1
					&& AsyncTrace->CompletedRun == Result.RunId && Result.RunId == Handle->RunId && Result.RunId != Expected.RunId
					&& AsyncTrace->Events.Num() == AsyncTrace->Calls.Num() && !Handle->Cancellation.RequestCancel());
				for (int32 Index = 0; Index < AsyncTrace->Events.Num(); ++Index)
				{
					const auto& Event = AsyncTrace->Events[Index];
					TestTrue(TEXT("阶段没有跨轮、乱序或丢失"), AsyncTrace->Calls.IsValidIndex(Index)
						&& Event.StepId == AsyncTrace->Calls[Index] && Event.RunId == Result.RunId
						&& Event.bCanCancel == (bFail || Index + 1 < AsyncTrace->Calls.Num()));
				}
				AddInfo(FString::Printf(TEXT("Run=%s sync=%s async=%s status=%d completions=%d"),
					*Result.RunId.ToString(), *Sync->Threads, *AsyncTrace->Threads, int32(Result.Status), AsyncTrace->Completions));
				return true;
			}));
		}
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateServiceClosedPanel, "HotUpdate.Core.Pipeline.ClosedPanel",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateServiceClosedPanel::RunTest(const FString&)
{
	using namespace HotUpdateBuildServiceTests;
	auto Service = MakeShared<FHotUpdateBuildService>();
	auto Closed = MakeShared<FTrace>();
	TWeakPtr<FTool> WeakTool;
	{
		auto Tool = MakeShared<FTool>();
		WeakTool = Tool;
		auto Panel = Subscribe(Closed);
		Service->Start({}, Tool, EMode::Preview, Steps(Closed, false), Panel);
	}
	TestTrue(TEXT("句柄和面板释放后仍由服务持有任务"), WeakTool.IsValid());
	auto Old = MakeShared<FTrace>();
	auto Current = MakeShared<FTrace>();
	auto Panel = Subscribe(Current);
	auto Previous = Service->Start({}, MakeShared<FTool>(), EMode::Preview, Steps(Old, false), Panel);
	auto Latest = Service->Start({}, MakeShared<FTool>(), EMode::Preview, Steps(Current, false), Panel);
	AddCommand(Until([this, Service, WeakTool, Closed, Panel, Previous, Latest, Current]()
	{
		if (!Service->IsIdle()) return false;
		TestTrue(TEXT("关窗不取消执行，终态释放任务，无悬挂通知"), !WeakTool.IsValid() && Closed->Threads == TEXT("GW")
			&& Closed->Completions == 0 && Closed->Events.IsEmpty());
		TestTrue(TEXT("重绑同一订阅只收到新 RunId"), Previous->Outcome.IsSet() && Previous->Outcome->Status == EStatus::Ready
			&& Latest->Outcome.IsSet() && Latest->Outcome->Status == EStatus::Ready && Current->Completions == 1
			&& Current->CompletedRun == Latest->RunId && Current->Events.Num() == 2
			&& Current->Events[0].RunId == Latest->RunId && Current->Events[1].RunId == Latest->RunId);
		return true;
	}));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateServiceSampling, "HotUpdate.Core.Pipeline.ProgressSampling",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateServiceSampling::RunTest(const FString&)
{
	using namespace HotUpdateBuildServiceTests;
	auto Service = MakeShared<FHotUpdateBuildService>();
	auto Trace = MakeShared<FTrace>();
	auto Panel = Subscribe(Trace);
	auto Handle = Service->Start({}, MakeShared<FTool>(), EMode::Preview,
		[](const FHotUpdateBuildStep& Step, FHotUpdateBuildContext& Context, const FHotUpdateBuildCancellation&)
		{
			if (Step.Role == ERole::Analysis)
			{
				for (int32 Index = 1; Index <= 4096; ++Index)
				{
					Context.ReportProgress(Index, 4096, TEXT("Hash"));
				}
				Context.ReportProgress(12, 4096, TEXT("Late"));
				Context.ReportProgress(1, 0, TEXT("Unknown"));
			}
			else
			{
				Context.ReportProgress(36, -1, TEXT("Busy"));
			}
			return FHotUpdateStepResult{ EAction::Continue, {}, false };
		}, Panel);
	AddCommand(Until([this, Service, Panel, Trace, Handle]()
	{
		if (!Service->IsIdle()) return false;
		const auto& Events = Trace->Events;
		TestTrue(TEXT("工作线程批量采样、终态前交付"), Handle->Outcome.IsSet() && Handle->Outcome->Status == EStatus::Ready
			&& Trace->Completions == 1 && Trace->bDeliveredOnGT && Events.Num() >= 2 && Events.Num() < 4096);
		if (Events.Num() < 2) return true;
		TestTrue(TEXT("未知总数只显示忙碌"), Events[0].Message == TEXT("Busy") && Events[0].Current == 0 && Events[0].Total == 0);
		for (int32 Index = 1; Index < Events.Num(); ++Index)
		{
			const auto& Item = Events[Index];
			TestTrue(TEXT("项进度单调"), Item.StepId == TEXT("PlanBase") && Item.RunId == Handle->RunId
				&& Item.bCanCancel && Item.bStepItems && Item.Current >= Events[Index - 1].Current
				&& Item.Current <= Item.Total && (Item.Total == 4096 || Item.Total == 0));
		}
		TestTrue(TEXT("最后一项不会被过期消息覆盖"), Events.Last().Current == 4096 && Events.Last().Message == TEXT("Hash"));
		AddInfo(FString::Printf(TEXT("4096 items -> %d GT progress events"), Events.Num() - 1));
		return true;
	}));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateServiceShutdown, "HotUpdate.Core.Pipeline.TaskShutdown",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateServiceShutdown::RunTest(const FString&)
{
	using namespace HotUpdateBuildServiceTests;
	struct FProbe
	{
		std::atomic<bool> Entered{false};
		std::atomic<bool> SawCancel{false};
	};
	auto Probe = MakeShared<FProbe>();
	auto Service = MakeShared<FHotUpdateBuildService>();
	auto Trace = MakeShared<FTrace>();
	auto Panel = Subscribe(Trace);
	TSharedPtr<FTool> Tool = MakeShared<FTool>();
	TWeakPtr<FTool> WeakTool = Tool;
	auto Handle = Service->Start({}, Tool.ToSharedRef(), EMode::InMemoryTest,
		[Probe](const FHotUpdateBuildStep& Step, FHotUpdateBuildContext&, const FHotUpdateBuildCancellation& Cancel)
		{
			if (Step.Role == ERole::Analysis)
			{
				Probe->Entered.store(true);
				const double Deadline = FPlatformTime::Seconds() + 10.0;
				while (!Cancel.IsCancellationRequested() && FPlatformTime::Seconds() < Deadline)
				{
					FPlatformProcess::SleepNoStats(0.001f);
				}
				Probe->SawCancel.store(Cancel.IsCancellationRequested());
			}
			return FHotUpdateStepResult{ EAction::Continue, {}, false };
		}, Panel);
	Tool.Reset();
	AddCommand(Until([this, Service, Probe, Trace, Panel, WeakTool, Handle]()
	{
		if (!Probe->Entered.load() && !Service->IsIdle()) return false;
		const int32 Before = Trace->Events.Num();
		Service->Shutdown();
		Service->Shutdown();
		TestTrue(TEXT("停止时先取消、等待独立工作线程结束再释放工具"), Probe->SawCancel.load()
			&& Service->IsIdle() && !WeakTool.IsValid() && Handle->Outcome.IsSet() && Handle->Outcome->Status == EStatus::Cancelled);
		TestTrue(TEXT("关闭后解除订阅"), Trace->Events.Num() == Before && Trace->Completions == 0);
		auto Rejected = Service->Start({}, MakeShared<FTool>(), EMode::InMemoryTest, Steps(Trace, false), Panel);
		TestTrue(TEXT("停止接单且新请求得到一次可识别的失败"), Rejected->Outcome.IsSet()
			&& Rejected->Outcome->Status == EStatus::Failed && Rejected->Outcome->Diagnostics.Num() == 1
			&& Rejected->Outcome->Diagnostics[0].Code == TEXT("BuildServiceStopped")
			&& Trace->Calls.IsEmpty() && Trace->Completions == 1 && Trace->CompletedRun == Rejected->RunId);
		return true;
	}));
	return true;
}

#endif
