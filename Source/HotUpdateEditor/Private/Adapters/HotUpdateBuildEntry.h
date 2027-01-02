// Copyright czm. All Rights Reserved.

#pragma once

#include "Adapters/HotUpdateBuildAdapter.h"
#include "Build/HotUpdateBuildService.h"

class FHotUpdateCustomPackageBuilder;
class FHotUpdatePatchPackageBuilder;

/** 面板与 Commandlet 共用同一个选择点。正常构造只走旧 Builder；不读写预设或用户配置。 */
class FHotUpdateBuildEntry
{
public:
	FHotUpdateBuildEntry() = default;
	void Base(FHotUpdateBaseVersionBuilder& Builder, const FHotUpdateBaseVersionBuildConfig& Config);
	// 同步返回结果；面板异步调用只通过原委托接收结果。
	FHotUpdatePatchPackageResult Patch(FHotUpdatePatchPackageBuilder& Builder,
		const FHotUpdatePatchPackageConfig& Config, EHotUpdateAndroidTextureFormat Texture);
	void Custom(FHotUpdateCustomPackageBuilder& Builder, const FHotUpdateCustomPackageConfig& Config);

#if WITH_DEV_AUTOMATION_TESTS
	/** 仅本测试实例生效。Execute 注入编译/Cook/提交等步骤，Tool 替换容器工具。 */
	struct FInjection
	{
		TSharedRef<IHotUpdateContainerTool> Tool;
		FHotUpdatePipelineCallbacks::FExecute Execute;
		TFunction<void(const FString&)> Log;
		TFunction<void(FHotUpdateBuildProgress)> Progress;
	};
	explicit FHotUpdateBuildEntry(FInjection Hooks) : Injection(MoveTemp(Hooks)) {}
#endif

private:
	bool UsePipeline() const;
#if WITH_DEV_AUTOMATION_TESTS
	void Record(FGuid Id) const;
	FHotUpdateBuildOutcome MissingOwner(EHotUpdateBuildKind Kind) const;
	FHotUpdateBuildOutcome Run(EHotUpdateBuildKind Kind, const HotUpdateBuildAdapter::FConversion& Input,
		TFunction<void(const FHotUpdateBuildOutcome&)> AsyncComplete = {});
	TOptional<FInjection> Injection;
	TSharedPtr<FHotUpdateBuildSubscription> Subscription;
	TUniquePtr<FHotUpdateBuildService> Service;
#endif
};
