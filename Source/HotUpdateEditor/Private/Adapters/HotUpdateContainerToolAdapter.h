// Copyright czm. All Rights Reserved.

#pragma once

#include "Build/HotUpdateContainerTool.h"
#include "HotUpdateEditorTypes.h"
#include "Templates/Function.h"

namespace HotUpdateContainerAdapter
{
	FHotUpdateContainerOptions FromLegacy(const FHotUpdateIoStoreConfig& Config);
	bool IsValidName(const FString& Name);
	/** 只校验可冻结的公开选项；本机参数在实际调用时检查。 */
	const TCHAR* ValidateOptions(const FHotUpdateContainerOptions& Options);
	bool ToLegacy(const FHotUpdateContainerOptions& Options, const FString& LocalKey, FHotUpdateIoStoreConfig& OutConfig);
}

/** 由 Editor 为单次任务创建；本机参数不进入 Core 请求。 */
class FHotUpdateContainerToolAdapter final : public IHotUpdateContainerTool
{
public:
	using FLegacyBuild = TFunction<FHotUpdateIoStoreResult(const TArray<FString>&, const FString&,
		const FHotUpdateIoStoreConfig&, const FString&)>;

	explicit FHotUpdateContainerToolAdapter(FString InLocalKey = {});
	FHotUpdateContainerToolAdapter(FString InLocalKey, FLegacyBuild InBuild);
	virtual FHotUpdateContainerToolResult Build(const FHotUpdateContainerToolInput& Input) override;

private:
	FString LocalKey;
	FLegacyBuild LegacyBuild;
};
