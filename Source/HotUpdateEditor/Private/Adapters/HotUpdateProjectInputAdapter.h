// Copyright czm. All Rights Reserved.

#pragma once

#include "Assets/ProjectInputCollector.h"

/** 只读项目入口。附加目录是调用方显式提供的包目录，不自动套用分包或白名单配置。 */
class FHotUpdateProjectInputAdapter
{
public:
	static FHotUpdateProjectInputs Collect(const FHotUpdateBuildRequest& Request,
		const TArray<FString>& AdditionalDirectories = {}, const FHotUpdateInputControl& Control = {});
};
