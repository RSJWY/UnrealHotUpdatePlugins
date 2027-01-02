// Copyright czm. All Rights Reserved.

#pragma once

#include "Planning/PatchPlan.h"

namespace HotUpdatePlanning
{
	void DigestInputs(const FHotUpdateBuildRequest& Request, const FHotUpdatePatchBaseline& Baseline,
		const FHotUpdateSourceSnapshot& Current, const FHotUpdateDependencyGraph& Graph,
		const FHotUpdatePatchEvidence& Evidence, FHotUpdatePatchPlan& Plan);
	FString DigestPlan(const FHotUpdatePatchPlan& Plan);
}
