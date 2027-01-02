// Copyright czm. All Rights Reserved.

#pragma once

#include "Containers/Set.h"
#include "Diff/SnapshotDiff.h"
#include "Planning/PatchBaselineResolver.h"
#include "Templates/Function.h"

enum class EHotUpdatePatchStatus : uint8 { Blocked, NoChanges, Ready, PlanStale };
enum class EHotUpdatePatchCookMode : uint8 { None, Full, Incremental, Skip };
enum class EHotUpdateProviderKind : uint8 { Unknown, Base, Historical, Current, Engine };

struct FHotUpdatePatchProvider
{
	EHotUpdateProviderKind Kind = EHotUpdateProviderKind::Unknown;
	FString OriginVersion; // Base 为原始首包；Historical 必须与下列容器同时匹配
	FString ContainerName;
};

/** 同次核实的事实，不是拟执行计划。键为规范包名或挂载键，不接收本机路径。 */
struct FHotUpdatePatchEvidence
{
	// 只接受核实过的 Base、Historical、Engine。Current 由分析器按实际入包集合判定。
	TMap<FString, FHotUpdatePatchProvider> VerifiedProviders;
	// 已确认无提供方且允许补入；仍要求有本次完整源记录和必需引用。
	TSet<FString> VerifiedMissingCanPack;
	TMap<FString, FHotUpdateMissingEvidence> Missing; // 交给 CompareSnapshots 逐键判定
	TMap<FString, TArray<FString>> RequiredSidecars; // 包名 -> 已知必需的后缀，如 .uexp、.ubulk
	EHotUpdateBuildContainerMode VerifiedAssetFormat = EHotUpdateBuildContainerMode::ProjectDefault;
	bool bCookConditionsChanged = false;
	FString EngineVersion; // 空时使用当前引擎版本
	FString BuildOptionsDigest; // 请求未包含的有效 Cook / 构建配置摘要
};

/** 纯值计划。只含虚拟键、历史清单里的相对文件名和摘要，不存储执行用的本机源/输出目录。 */
struct HOTUPDATECORE_API FHotUpdatePatchPlan
{
	// Runtime 是 Core 的私有依赖；仅访问容器成员的调用者需包含 Core/HotUpdateTypes.h。
	FHotUpdatePatchPlan();
	~FHotUpdatePatchPlan();
	FHotUpdatePatchPlan(const FHotUpdatePatchPlan&);
	FHotUpdatePatchPlan(FHotUpdatePatchPlan&&) noexcept;
	FHotUpdatePatchPlan& operator=(const FHotUpdatePatchPlan&);
	FHotUpdatePatchPlan& operator=(FHotUpdatePatchPlan&&) noexcept;

	EHotUpdatePatchStatus Status = EHotUpdatePatchStatus::Blocked;
	FHotUpdatePatchIdentity Identity;
	EHotUpdateBuildContainerMode EffectiveMode = EHotUpdateBuildContainerMode::ProjectDefault;
	FHotUpdateSnapshotDiff Diff;
	TArray<FHotUpdateDiagnostic> Diagnostics;
	TMap<FString, FHotUpdatePatchProvider> Providers;
	bool bCompile = false;
	EHotUpdatePatchCookMode CookMode = EHotUpdatePatchCookMode::None; // 仅 Full 表示全量
	TArray<FString> PackagesToCook; // 仅 Incremental 传给 Cook
	TArray<FString> PackagesToPack;
	TArray<FString> FilesToPack;
	TMap<FString, FName> PackReasons;
	TArray<FHotUpdateContainerInfo> InheritedContainers;
	TArray<FString> RequiredCookOutputs; // 包名 + 后缀，另含 IoStore 元数据名；不是磁盘路径
	int64 SourceBytesToPack = 0; // Diff 增改字节 + 经核实需补入的源大小
	FString CookInputDigest; // 供缓存来源核对，不依赖选择运行还是跳过 Cook
	TMap<FString, FString> InputSections; // 供复核区分范围、基线、构建配置等变化
	FString InputDigest;
	FString PlanDigest;
};

/** 复核时从零采集，不用预览返回的文件清单作枚举范围。 */
struct FHotUpdatePatchInputs
{
	FHotUpdateBuildRequest Request;
	FHotUpdatePatchBaseline Baseline;
	FHotUpdateSourceSnapshot Current;
	FHotUpdateDependencyGraph Graph;
	FHotUpdatePatchEvidence Evidence;
};

enum class EHotUpdatePatchCheckpoint : uint8 { BeforeBuild, BeforeCommit };

/** 本机独立核验结果，不进可移植摘要。Skip 在执行前也必须逐件验证缓存来源和产物。 */
struct FHotUpdatePatchChecks
{
	bool bOutputVerified = false; // 输出位置、归属与冲突检查
	FString CookInputDigest; // 来自已验证的缓存 / 本次 Cook 记录
	TSet<FString> VerifiedCookOutputs; // 仅本次计划需用的包和格式元数据
};

namespace HotUpdatePlanning
{
	HOTUPDATECORE_API FHotUpdatePatchPlan AnalyzePatch(const FHotUpdateBuildRequest& Request,
		const FHotUpdatePatchBaseline& Baseline, const FHotUpdateSourceSnapshot& Current,
		const FHotUpdateDependencyGraph& Graph, const FHotUpdatePatchEvidence& Evidence = {});

	/** 两个关口都重采集并重新分析。仅返回的新计划为 Ready 时可继续，不消费外来计划列出的路径。 */
	HOTUPDATECORE_API FHotUpdatePatchPlan RevalidatePatch(const FHotUpdatePatchPlan& Preview,
		TFunctionRef<bool(FHotUpdatePatchInputs&)> Recollect,
		TFunctionRef<FHotUpdatePatchChecks(const FHotUpdatePatchInputs&, const FHotUpdatePatchPlan&)> Inspect,
		EHotUpdatePatchCheckpoint Checkpoint = EHotUpdatePatchCheckpoint::BeforeBuild);
}
