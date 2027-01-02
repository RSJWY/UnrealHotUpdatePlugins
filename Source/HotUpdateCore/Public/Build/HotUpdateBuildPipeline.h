// Copyright czm. All Rights Reserved.

#pragma once

#include "Build/HotUpdateBuildContext.h"
#include "Containers/ArrayView.h"
#include "Templates/Function.h"
#include "Templates/UniquePtr.h"
#include <atomic>

enum class EHotUpdateRunMode : uint8
{
	Build, Preview,
#if WITH_DEV_AUTOMATION_TESTS
	InMemoryTest, // 纯数据替身：不申请写权，不允许写共享配置。
#endif
};
enum class EHotUpdateStepThread : uint8 { GameThread, Worker };
enum class EHotUpdateStepRole : uint8 { Required, Analysis, Optional, Commit };
enum class EHotUpdateStepAction : uint8 { Continue, Skipped, StopNoChanges, Blocked, Failed, Cancelled };

/** Input / Output 是上下文中本步依赖和交付的业务数据名，不是文件路径。 */
struct FHotUpdateBuildStep
{
	FName StepId;
	EHotUpdateStepThread Thread;
	FName Input;
	FName Output;
	EHotUpdateStepRole Role = EHotUpdateStepRole::Required;
};

struct FHotUpdateStepResult
{
	EHotUpdateStepAction Action = EHotUpdateStepAction::Failed;
	TArray<FHotUpdateDiagnostic> Diagnostics;
	// 只有 Commit 步骤确认本地提交（需要注册时包括注册读回）后才置位。
	bool bCommitted = false;
};

struct FHotUpdateBuildProgress
{
	FGuid RunId;
	FName StepId;
	int32 Current = 0;
	int32 Total = 0;
	FString Message;
	bool bCanCancel = false;
	// false：04-A 的步骤序号/步骤数；true：阶段内的项数，Total == 0 只显示忙碌。
	bool bStepItems = false;
};

/** 可复制到观察者和长操作。只有此句柄允许与执行线程并发使用。 */
class HOTUPDATECORE_API FHotUpdateBuildCancellation
{
public:
	bool RequestCancel() const;
	bool IsCancellationRequested() const;

private:
	friend class FHotUpdateBuildPipeline;
	FHotUpdateBuildCancellation() = default;
	bool Close() const;

	enum class EState : uint8 { Open, Requested, Closed };
	TSharedRef<std::atomic<EState>, ESPMode::ThreadSafe> State =
		MakeShared<std::atomic<EState>, ESPMode::ThreadSafe>(EState::Open);
};

struct FHotUpdatePipelineCallbacks
{
	// 步骤只同步返回本步结果，不能持有上下文引用或通知整轮完成。
	// 长任务轮询取消；工具不能安全中止时仍须等本轮进程退出后才可返回。
	using FExecute = TFunction<FHotUpdateStepResult(const FHotUpdateBuildStep&, FHotUpdateBuildContext&,
		const FHotUpdateBuildCancellation&)>;
	FExecute Execute;
	TFunction<void(FHotUpdateBuildProgress)> OnProgress;
	TFunction<void(const FHotUpdateBuildOutcome&)> OnComplete;
};

/**
 * 每个实例只执行一次。Run 在调用线程串行推进；分段调度方按 NextStep()->Thread
 * 派发一次 Advance，返回后再读下一步。无有效步骤也须 Advance 一次以交付启动错误。
 * 所有回调在当前推进线程调用；调度方负责转交进度副本和终态，禁止并发或重入推进。
 */
class HOTUPDATECORE_API FHotUpdateBuildPipeline
{
public:
	/** Build 必须传入已有项目目录；显式输出取 Request.OutputRoot。预览不访问工作目录。 */
	FHotUpdateBuildPipeline(FHotUpdateBuildRequest Request, TSharedRef<IHotUpdateContainerTool> Tool,
		EHotUpdateRunMode Mode, FHotUpdatePipelineCallbacks Callbacks, FString ProjectRoot = {});
	~FHotUpdateBuildPipeline();

	FGuid GetRunId() const { return Context.RunId; }
	FHotUpdateBuildCancellation GetCancellation() const { return Cancellation; }
	const FHotUpdateBuildStep* NextStep() const;
	bool IsFinished() const { return bFinished; }
	const FHotUpdateBuildOutcome* GetOutcome() const { return bFinished ? &Outcome : nullptr; }

	/** 最多调用一个业务步骤，返回是否尚需推进。 */
	bool Advance();
	FHotUpdateBuildOutcome Run();

private:
	friend class FHotUpdateBuildService;
	bool PrepareWorkspace();
	bool Finish(EHotUpdateBuildStatus Status);
	bool Fail(FName Code, const TCHAR* Message);

	FHotUpdateBuildContext Context;
	FHotUpdateBuildCancellation Cancellation;
	FHotUpdatePipelineCallbacks Hooks;
	TConstArrayView<FHotUpdateBuildStep> Steps;
	EHotUpdateRunMode Mode;
	TUniquePtr<FHotUpdateBuildWorkspace> Workspace;
	int32 Index = 0;
	bool bAdvancing = false;
	bool bFinished = false;
	FHotUpdateBuildOutcome Outcome;
};
