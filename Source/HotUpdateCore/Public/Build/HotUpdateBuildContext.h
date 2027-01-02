// Copyright czm. All Rights Reserved.

#pragma once

#include "Build/HotUpdateBuildOutcome.h"
#include "Misc/Guid.h"
#include "Misc/Optional.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"

struct FHotUpdateSourceSnapshot;
struct FHotUpdatePatchPlan;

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

	/** 只能在当前步骤内同步调用。Total <= 0 表示忙碌，不推测百分比。 */
	void ReportProgress(int32 Current, int32 Total, const FString& Message) const
	{
		if (ReportItems) ReportItems(Current, Total, Message);
	}

private:
	friend class FHotUpdateBuildPipeline;
	TFunction<void(int32, int32, const FString&)> ReportItems;
};
