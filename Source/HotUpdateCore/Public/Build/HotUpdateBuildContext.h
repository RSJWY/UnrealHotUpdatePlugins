// Copyright czm. All Rights Reserved.

#pragma once

#include "Build/HotUpdateBuildOutcome.h"
#include "Misc/Guid.h"
#include "Misc/Optional.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"

struct FHotUpdateSourceSnapshot;
struct FHotUpdatePatchPlan;
class FHotUpdateBuildWorkspace;
enum class EHotUpdateIntermediate : uint8 { MinimalPackageConfig, BasePackage };

struct FHotUpdateResolvedBuildPaths
{
	FString BaselineFile;
	FString VersionDirectory;
	FString CookedDirectory;
	FString WorkingDirectory;
};

/** 单次执行独占的上下文。请求冻结后，步骤只写各自的输出。 */
struct FHotUpdateBuildContext
{
	FHotUpdateBuildContext(TSharedRef<const FHotUpdateBuildRequest> InRequest, TSharedRef<IHotUpdateContainerTool> InTool)
		: Request(MoveTemp(InRequest)), ContainerTool(MoveTemp(InTool))
	{
	}

	FHotUpdateBuildContext(const FHotUpdateBuildContext&) = delete;
	FHotUpdateBuildContext& operator=(const FHotUpdateBuildContext&) = delete;

	const FGuid RunId = FGuid::NewGuid();
	const TSharedRef<const FHotUpdateBuildRequest> Request;
	const TSharedRef<IHotUpdateContainerTool> ContainerTool;
	FHotUpdateResolvedBuildPaths ResolvedPaths;
	FString RootBaseVersion;
	TSharedPtr<const FHotUpdateSourceSnapshot> SourceSnapshot;
	TOptional<FHotUpdateBuildDiff> Diff;
	TSharedPtr<const FHotUpdatePatchPlan> Plan;
	TOptional<FHotUpdateContainerToolResult> ToolResult;
	FHotUpdateBuildArtifacts Artifacts;

	/** 只在写任务步骤内可用。文件仅供本轮子进程只读，失败时向步骤的诊断列表追加原因。 */
	HOTUPDATECORE_API bool WriteIntermediate(EHotUpdateIntermediate File, const FString& Json,
		TArray<FHotUpdateDiagnostic>& Diagnostics);

	/** 只能在当前步骤内同步调用。Total <= 0 表示忙碌，不推测百分比。 */
	void ReportProgress(int32 Current, int32 Total, const FString& Message) const
	{
		if (ReportItems) ReportItems(Current, Total, Message);
	}

private:
	friend class FHotUpdateBuildPipeline;
	friend class FHotUpdateLocalCommit;
	TSharedPtr<struct FHotUpdateLocalCommitState> LocalCommit;
	bool bInCommitStep = false;
	FHotUpdateBuildWorkspace* Workspace = nullptr;
	TFunction<void(int32, int32, const FString&)> ReportItems;
};
