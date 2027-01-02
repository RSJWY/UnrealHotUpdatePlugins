// Copyright czm. All Rights Reserved.

#pragma once

#include "Build/HotUpdateBuildPipeline.h"
#include "Version/HotUpdateRegistry.h"

/** 绝对路径。首包的 -archivedirectory 是 StagedOutput 的父目录；基线单独写 StagedVersion。
 * 补丁 Output 和 Version 相同；自定义包只有 Output，不读写版本表。
 */
struct FHotUpdateLocalCommitPaths
{
	FString StagedOutput;
	FString FinalOutput;
	FString StagedVersion;
	FString FinalVersion;
};

struct FHotUpdateCommitSpace
{
	uint64 OutputBytes = 0;
	uint64 BaseVersionBytes = 0; // 仅首包的独立基线
};

enum class EHotUpdateCommitPoint : uint8
{
	StagingReady, Prepared, BeforeRename, AfterRename, BeforeReplace, AfterReplace, BeforeFinish,
	BeforeRollback, AfterRollback
};
enum class EHotUpdateCommitFault : uint8 { None, Fail, Interrupt };

/** 仅在 04 的 Build 步骤内同步使用。状态属于 Context；没有独立写锁、后台任务或完成通知。 */
class HOTUPDATECORE_API FHotUpdateLocalCommit
{
public:
	/** 在新写路径首步调用。只处理本项目未结束的记录；归属不明时保留现场并阻止写入。 */
	static bool Recover(FHotUpdateBuildContext& Context, TArray<FHotUpdateDiagnostic>& Diagnostics);

	/** 分析通过后、启动输出工具前调用。也会先执行 Recover。返回本轮独占的空暂存目录。 */
	static bool Begin(FHotUpdateBuildContext& Context, FHotUpdateLocalCommitPaths& Out,
		TArray<FHotUpdateDiagnostic>& Diagnostics, FHotUpdateCommitSpace Space = {});

	/** 在 ValidateRelease / ValidateCustomOutput 中调用。传入生成器已验证的全部暂存文件绝对路径，
	 * 不是扫描结果的通配符；若需保留空目录，也须显式列出。Context.Artifacts 中必须是最终路径；
	 * 按标准布局补齐清单路径。
	 * 本步独立读回、哈希、核对文件全集并生成内存候选表，不提交。
	 */
	static bool Prepare(FHotUpdateBuildContext& Context, const TArray<FString>& ExpectedStagedFiles,
		TArray<FHotUpdateDiagnostic>& Diagnostics);

	/** 仅从不可取消的 Commit 步骤返回本结果。Revalidate 按本轮冻结输入复核计划，
	 * ReadBack 只在实际读回并确认后更新，无法确认时保留调用方原视图。
	 */
	static FHotUpdateStepResult Commit(FHotUpdateBuildContext& Context,
		TFunctionRef<bool(TArray<FHotUpdateDiagnostic>&)> Revalidate, FHotUpdateRegistrySnapshot* ReadBack = nullptr);

#if WITH_DEV_AUTOMATION_TESTS
	/** 每轮独立。改名/撤回断点的 Index 从 0 起；Interrupt 模拟进程中断，跳过同步撤回。 */
	static void SetTestHook(FHotUpdateBuildContext& Context,
		TFunction<EHotUpdateCommitFault(EHotUpdateCommitPoint, int32)> Hook);
#endif
};
