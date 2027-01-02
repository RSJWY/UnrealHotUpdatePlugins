// Copyright czm. All Rights Reserved.

#pragma once

#include "Build/HotUpdateBuildPipeline.h"

/** 由面板持有，在游戏线程释放即退订。复用同一订阅会自动忽略上一轮的事件。 */
struct FHotUpdateBuildSubscription
{
	TFunction<void(FHotUpdateBuildProgress)> OnProgress;
	TFunction<void(const FHotUpdateBuildOutcome&)> OnComplete;

private:
	friend class FHotUpdateBuildService;
	FGuid RunId;
};

/** 可选的观察句柄，不持有任务。Outcome 在游戏线程交付；只有 Cancellation 可跨线程调用。 */
struct FHotUpdateAsyncBuild
{
	explicit FHotUpdateAsyncBuild(const FHotUpdateBuildPipeline& Run)
		: RunId(Run.GetRunId()), Cancellation(Run.GetCancellation())
	{
	}

	const FGuid RunId;
	const FHotUpdateBuildCancellation Cancellation;
	TOptional<FHotUpdateBuildOutcome> Outcome;
};

/**
 * 由宿主模块在游戏线程创建、使用和关闭。异步步骤只按声明的线程执行；
 * Worker 步骤必须自足，禁止等待游戏线程。同步 Commandlet 直接用 Pipeline.Run()。
 */
class HOTUPDATECORE_API FHotUpdateBuildService
{
public:
	FHotUpdateBuildService();
	~FHotUpdateBuildService();
	FHotUpdateBuildService(const FHotUpdateBuildService&) = delete;
	FHotUpdateBuildService& operator=(const FHotUpdateBuildService&) = delete;

	/** Execute 不得捕获面板或栈引用。订阅者仅在游戏线程收到每帧合并的项进度和一次终态。 */
	TSharedRef<const FHotUpdateAsyncBuild> Start(FHotUpdateBuildRequest Request,
		TSharedRef<IHotUpdateContainerTool> Tool, EHotUpdateRunMode Mode,
		FHotUpdatePipelineCallbacks::FExecute Execute, TWeakPtr<FHotUpdateBuildSubscription> Subscriber = {},
		FString ProjectRoot = {});

	bool IsIdle() const;

	/** 停止接单，解除订阅并请求取消；返回前等待独立工作线程真正退出。可重复调用。 */
	void Shutdown();

private:
	struct FTask;
	struct FState;
	TSharedRef<FState> State;
};
