// Copyright czm. All Rights Reserved.

#pragma once

#include "Build/HotUpdateBuildContext.h"
#include "HotUpdateBaseVersionBuilder.h"
#include "Templates/ValueOrError.h"

namespace HotUpdateBuildAdapter
{
	/** 旧数组本身不携带状态，必须由知道收集进度的调用方传入。 */
	struct FInputSources
	{
		EHotUpdateInputSource Assets = EHotUpdateInputSource::Uncollected;
		EHotUpdateInputSource NonAssets = EHotUpdateInputSource::Uncollected;
	};

	/** 面板已经取出的值。适配器不读取控件、设置对象或 INI。 */
	struct FPatchControls
	{
		bool bSkipCook = false;
		bool bIncrementalCook = false;
		bool bSkipBuild = false;
		bool bEncryptIndex = false;
		bool bEncryptContent = false;
		bool bHasLocalKey = false;
	};

	/** 兼容旧入口的原始开关与执行方式不进入业务请求。 */
	struct FInvocation
	{
		TSharedRef<const FHotUpdateBuildRequest> Request;
		bool bSynchronousMode;
		bool bUsedDefaultOutput;
		bool bIncrementalWhenSkipped;

		FHotUpdateBuildContext Start(FString LocalKey = {}) const;
	};

	using FConversion = TValueOrError<FInvocation, FHotUpdateDiagnostic>;

	FConversion FromBase(const FHotUpdateBaseVersionBuildConfig& Config, FInputSources Sources);
	// Commandlet 已经解析基准和选项，旧 PatchConfig 缺少 Texture 字段，单独传入。
	FConversion FromPatch(const FHotUpdatePatchPackageConfig& Config, EHotUpdateAndroidTextureFormat Texture, FInputSources Sources);
	FConversion FromPatchPanel(const FHotUpdatePackageConfig& Config, const FPatchControls& Controls);
	FConversion FromCustom(const FHotUpdateCustomPackageConfig& Config);

	// 只还原旧结构能表达的值。纹理与收集完成标记仍由本次 Request 持有。
	TValueOrError<FHotUpdateBaseVersionBuildConfig, FHotUpdateDiagnostic> ToBase(const FInvocation& Invocation);
	TValueOrError<FHotUpdatePatchPackageConfig, FHotUpdateDiagnostic> ToPatch(const FInvocation& Invocation, const FString& LocalKey = {});
	TValueOrError<FHotUpdateCustomPackageConfig, FHotUpdateDiagnostic> ToCustom(const FInvocation& Invocation, const FString& LocalKey = {});

	FHotUpdateBaseVersionBuildResult ToBaseResult(const FHotUpdateBuildOutcome& Outcome);
	FHotUpdatePatchPackageResult ToPatchResult(const FHotUpdateBuildOutcome& Outcome);
	FHotUpdateCustomPackageResult ToCustomResult(const FHotUpdateBuildOutcome& Outcome);
}
