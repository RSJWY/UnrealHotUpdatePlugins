// Copyright czm. All Rights Reserved.

#include "Build/HotUpdateBuildService.h"

#include "CoreGlobals.h"
#include "HAL/CriticalSection.h"
#include "HAL/Runnable.h"
#include "HAL/RunnableThread.h"
#include "Misc/CoreDelegates.h"
#include "Misc/ScopeLock.h"
#include "Templates/UniquePtr.h"
#include "Templates/UnrealTemplate.h"

struct FHotUpdateBuildService::FTask final : FRunnable
{
	FTask(FHotUpdateBuildRequest Request, TSharedRef<IHotUpdateContainerTool> Tool, EHotUpdateRunMode Mode,
		FHotUpdatePipelineCallbacks::FExecute Execute, TWeakPtr<FHotUpdateBuildSubscription> InSubscriber,
		FString ProjectRoot)
		: Pipeline(MoveTemp(Request), MoveTemp(Tool), Mode,
			{ MoveTemp(Execute), [this](FHotUpdateBuildProgress Event) { Sample(MoveTemp(Event)); }, {} },
			MoveTemp(ProjectRoot))
		, Handle(MakeShared<FHotUpdateAsyncBuild>(Pipeline))
		, Subscriber(MoveTemp(InSubscriber))
	{
	}

	bool NeedsWorker() const
	{
		const auto* Next = Pipeline.NextStep();
		return Next && Next->Thread == EHotUpdateStepThread::Worker;
	}

	// 连续的纯数据步骤共享一个线程。到达 GT 边界直接退出，不排队等待 GT 回调。
	virtual uint32 Run() override
	{
		while (NeedsWorker() && Pipeline.Advance())
		{
		}
		bReturned.store(true);
		return 0;
	}

	void Join()
	{
		if (Worker)
		{
			Worker->WaitForCompletion();
			Worker.Reset();
		}
	}

	void Sample(FHotUpdateBuildProgress Event)
	{
		// 进入步骤时还不知道项数。每个阶段每帧仅保留最后一个快照，不为每个哈希排任务。
		if (!Event.bStepItems)
		{
			Event.bStepItems = true;
			Event.Current = Event.Total = 0;
		}
		FScopeLock Guard(&ProgressLock);
		if (!Pending.IsEmpty() && Pending.Last().StepId == Event.StepId)
		{
			Pending.Last() = MoveTemp(Event);
		}
		else
		{
			Pending.Add(MoveTemp(Event));
		}
	}

	void FlushProgress()
	{
		TArray<FHotUpdateBuildProgress> Events;
		{
			FScopeLock Guard(&ProgressLock);
			Events = MoveTemp(Pending);
		}
		for (auto& Event : Events)
		{
			const auto Target = Subscriber.Pin();
			if (!Target || Target->RunId != Event.RunId) break;
			if (Target->OnProgress) Target->OnProgress(MoveTemp(Event));
		}
	}

	void Publish(bool bStartRejected = false)
	{
		if (Handle->Outcome.IsSet() || !Pipeline.IsFinished()) return;
		Handle->Outcome.Emplace(MoveTemp(Pipeline.Outcome));
		const auto Target = Subscriber.Pin();
		if (Target && (bStartRejected || Target->RunId == Handle->RunId) && Target->OnComplete)
		{
			Target->OnComplete(Handle->Outcome.GetValue());
		}
	}

	void Pump()
	{
		if (Worker)
		{
			// bReturned 仅允许开始 join，不能当作线程已退出或模块可卸载的证明。
			if (bReturned.load()) Join();
		}
		else if (NeedsWorker() && !Handle->Cancellation.IsCancellationRequested())
		{
			bReturned.store(false);
			Worker.Reset(FRunnableThread::Create(this, TEXT("HotUpdateBuild")));
			if (!Worker) Pipeline.Fail(TEXT("WorkerStartFailed"), TEXT("无法启动构建工作线程。"));
		}
		else
		{
			Pipeline.Advance();
		}
		FlushProgress();
		if (!Worker) Publish();
	}

	FHotUpdateBuildPipeline Pipeline;
	TSharedRef<FHotUpdateAsyncBuild> Handle;
	TWeakPtr<FHotUpdateBuildSubscription> Subscriber;
	TUniquePtr<FRunnableThread> Worker;
	std::atomic<bool> bReturned{false};
	FCriticalSection ProgressLock;
	TArray<FHotUpdateBuildProgress> Pending;
};

struct FHotUpdateBuildService::FState
{
	void Tick()
	{
		check(IsInGameThread());
		if (bTicking || Tasks.IsEmpty()) return;
		TGuardValue<bool> Guard(bTicking, true);
		// 回调可以启动下一轮或关闭服务；快照保证正在派发的任务不会在回调中析构。
		const auto Frame = Tasks;
		for (const auto& Task : Frame)
		{
			if (bStopped) break;
			Task->Pump();
			if (Task->Handle->Outcome.IsSet()) Tasks.RemoveSingleSwap(Task);
		}
	}

	TArray<TSharedRef<FTask>> Tasks;
	FDelegateHandle FrameHandle;
	bool bTicking = false;
	bool bStopped = false;
};

FHotUpdateBuildService::FHotUpdateBuildService()
	: State(MakeShared<FState>())
{
	check(IsInGameThread());
	State->FrameHandle = FCoreDelegates::OnEndFrame.AddSP(State, &FState::Tick);
}

FHotUpdateBuildService::~FHotUpdateBuildService()
{
	Shutdown();
}

TSharedRef<const FHotUpdateAsyncBuild> FHotUpdateBuildService::Start(FHotUpdateBuildRequest Request,
	TSharedRef<IHotUpdateContainerTool> Tool, EHotUpdateRunMode Mode, FHotUpdatePipelineCallbacks::FExecute Execute,
	TWeakPtr<FHotUpdateBuildSubscription> Subscriber, FString ProjectRoot)
{
	check(IsInGameThread());
	auto Task = MakeShared<FTask>(MoveTemp(Request), MoveTemp(Tool), Mode, MoveTemp(Execute), MoveTemp(Subscriber),
		MoveTemp(ProjectRoot));
	if (State->bStopped)
	{
		Task->Pipeline.Fail(TEXT("BuildServiceStopped"), TEXT("构建服务已经关闭。"));
		Task->Publish(true);
	}
	else if (Mode == EHotUpdateRunMode::Build && !Task->Pipeline.PrepareWorkspace())
	{
		// 拒绝同面板的重复提交时不改写正在执行的 RunId。
		Task->Publish(true);
	}
	else
	{
		if (const auto Target = Task->Subscriber.Pin()) Target->RunId = Task->Handle->RunId;
		State->Tasks.Add(Task);
	}
	return Task->Handle;
}

bool FHotUpdateBuildService::IsIdle() const
{
	check(IsInGameThread());
	return State->Tasks.IsEmpty();
}

void FHotUpdateBuildService::Shutdown()
{
	check(IsInGameThread());
	if (State->bStopped) return;
	State->bStopped = true;
	FCoreDelegates::OnEndFrame.Remove(State->FrameHandle);
	for (const auto& Task : State->Tasks)
	{
		Task->Subscriber.Reset();
		Task->Handle->Cancellation.RequestCancel();
	}
	for (const auto& Task : State->Tasks)
	{
		Task->Join();
		// 尚未开始或停在步骤之间时由执行器消费取消；已结束的提交保留其真实结果。
		if (!Task->Pipeline.IsFinished()) Task->Pipeline.Advance();
		Task->Publish();
	}
	State->Tasks.Reset();
}
