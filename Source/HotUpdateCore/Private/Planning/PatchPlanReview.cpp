// Copyright czm. All Rights Reserved.

#include "Planning/PatchPlan.h"
#include "Planning/PatchPlanDigest.h"

namespace HotUpdatePlanning
{
	static void ReviewError(FHotUpdatePatchPlan& Plan, FName Code, const FString& Key, const FString& Message)
	{
		if (Plan.Status == EHotUpdatePatchStatus::NoChanges)
		{
			const auto NoChanges = [](const auto& D) { return D.Code == TEXT("NoChanges"); };
			Plan.Diagnostics.RemoveAll(NoChanges);
			Plan.Diff.Diagnostics.RemoveAll(NoChanges);
		}
		Plan.Status = Code == TEXT("PlanStale") ? EHotUpdatePatchStatus::PlanStale : EHotUpdatePatchStatus::Blocked;
		Plan.Diagnostics.Add({ Code, EHotUpdateDiagnosticSeverity::Error, TEXT("RevalidatePatch"), Key, Message,
			TEXT("请重新核实输入和本机产物，刷新预览后再构建。") });
	}

	static void ExplainChanges(const FHotUpdatePatchPlan& Preview, FHotUpdatePatchPlan& Fresh)
	{
		ReviewError(Fresh, TEXT("PlanStale"), TEXT("Plan"), TEXT("执行依据已变化，不能继续使用预览计划。"));
		for (const auto& Section : Fresh.InputSections)
		{
			if (Preview.InputSections.FindRef(Section.Key) != Section.Value)
			{
				ReviewError(Fresh, TEXT("PlanStale"), Section.Key, TEXT("此组输入与预览不一致。"));
			}
		}
		// 对照新旧全量键集，而非只看增改数。输入丢失时使用本次扫描错误，不把截断解释成批量删除。
		if (Fresh.Diff.Status == EHotUpdateDiffStatus::Blocked) return;
		using FChange = FHotUpdateSnapshotChange;
		TMap<FString, const FChange*> Old;
		for (const auto* Rows : { &Preview.Diff.Added, &Preview.Diff.Modified, &Preview.Diff.Unchanged })
		{
			for (const auto& Row : *Rows) Old.Add(Row.Key, &Row);
		}
		for (const auto* Rows : { &Fresh.Diff.Added, &Fresh.Diff.Modified, &Fresh.Diff.Unchanged })
		{
			for (const auto& Row : *Rows)
			{
				const FChange* Previous = nullptr;
				if (!Old.RemoveAndCopyValue(Row.Key, Previous))
				{
					ReviewError(Fresh, TEXT("PlanStale"), Row.Key, TEXT("预览后新增源记录。"));
				}
				else if (Previous->NewHash != Row.NewHash || Previous->NewSize != Row.NewSize || Previous->Kind != Row.Kind
					|| Previous->OldHash != Row.OldHash || Previous->OldSize != Row.OldSize)
				{
					ReviewError(Fresh, TEXT("PlanStale"), Row.Key, TEXT("源记录或基准内容已变化。"));
				}
			}
		}
		for (const auto& Pair : Old)
		{
			ReviewError(Fresh, TEXT("PlanStale"), Pair.Key, TEXT("本次未再采集到预览中的源记录。"));
		}
	}

	static void CheckLocalOutputs(FHotUpdatePatchPlan& Plan, const FHotUpdatePatchChecks& Checks,
		EHotUpdatePatchCheckpoint Checkpoint)
	{
		if (!Checks.bOutputVerified)
		{
			ReviewError(Plan, TEXT("OutputNotVerified"), TEXT("Output"), TEXT("本机输出位置、归属或版本冲突检查未通过。"));
		}
		if (Plan.CookMode == EHotUpdatePatchCookMode::None
			|| (Checkpoint == EHotUpdatePatchCheckpoint::BeforeBuild && Plan.CookMode != EHotUpdatePatchCookMode::Skip))
		{
			return;
		}
		if (Checks.CookInputDigest.IsEmpty() || Checks.CookInputDigest != Plan.CookInputDigest)
		{
			ReviewError(Plan, TEXT("CookInputMismatch"), TEXT("Cook"), TEXT("Cook 记录缺失或来源与本次输入不符。"));
		}
		int32 Matched = 0;
		for (const auto& Key : Plan.RequiredCookOutputs)
		{
			if (Checks.VerifiedCookOutputs.Contains(Key))
			{
				++Matched;
			}
			else
			{
				ReviewError(Plan, TEXT("MissingCookOutput"), Key, TEXT("缺少已核实的必要 Cook 产物，请重新 Cook。"));
			}
		}
		if (Matched != Checks.VerifiedCookOutputs.Num())
		{
			ReviewError(Plan, TEXT("UnexpectedCookOutput"), TEXT("Cook"), TEXT("待入包的 Cook 产物集合有计划外变化。"));
		}
	}

	FHotUpdatePatchPlan RevalidatePatch(const FHotUpdatePatchPlan& Preview,
		TFunctionRef<bool(FHotUpdatePatchInputs&)> Recollect,
		TFunctionRef<FHotUpdatePatchChecks(const FHotUpdatePatchInputs&, const FHotUpdatePatchPlan&)> Inspect,
		EHotUpdatePatchCheckpoint Checkpoint)
	{
		FHotUpdatePatchInputs Inputs;
		FHotUpdatePatchPlan Fresh;
		if (!Recollect(Inputs))
		{
			ReviewError(Fresh, TEXT("PlanStale"), TEXT("Inputs"), TEXT("无法重新采集完整输入，不能继续执行。"));
			return Fresh;
		}
		Fresh = AnalyzePatch(Inputs.Request, Inputs.Baseline, Inputs.Current, Inputs.Graph, Inputs.Evidence);
		// 不能只比较保存的两个摘要。检查旧值本身，并且只把刚从可信采集结果重新计算出的值交给本机核验。
		if ((Preview.Status != EHotUpdatePatchStatus::Ready && Preview.Status != EHotUpdatePatchStatus::NoChanges)
			|| Preview.PlanDigest.IsEmpty() || DigestPlan(Preview) != Preview.PlanDigest)
		{
			ReviewError(Fresh, TEXT("PlanStale"), TEXT("Preview"), TEXT("原预览无效或计划内容已被改写。"));
		}
		else if (Fresh.Status != Preview.Status || Fresh.InputDigest != Preview.InputDigest || Fresh.PlanDigest != Preview.PlanDigest)
		{
			ExplainChanges(Preview, Fresh);
		}
		else if (Fresh.Status == EHotUpdatePatchStatus::Ready)
		{
			CheckLocalOutputs(Fresh, Inspect(Inputs, Fresh), Checkpoint);
		}
		Fresh.Diagnostics.StableSort([](const auto& A, const auto& B) { return A.Severity > B.Severity; });
		return Fresh;
	}
}
