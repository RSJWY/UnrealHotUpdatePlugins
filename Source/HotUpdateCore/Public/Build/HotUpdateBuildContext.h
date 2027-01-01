// Copyright czm. All Rights Reserved.

#pragma once

#include "Build/HotUpdateBuildOutcome.h"
#include "Misc/Guid.h"
#include "Misc/Optional.h"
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
};
