// Copyright czm. All Rights Reserved.

#include "Assets/ProjectInputCollector.h"
#include "Containers/Set.h"
#include "CoreGlobals.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/PathViews.h"

namespace HotUpdateInputCollector
{
	using EStatus = EHotUpdateInputStatus;
	using EState = EHotUpdateInputRegistryState;
	using EStep = EHotUpdateInputRegistryStep;

	static void Fail(FHotUpdateProjectInputs& Out, EStatus Status, FName Code, const TCHAR* Message,
		const FString& Key = {}, const TCHAR* Remedy = TEXT("请检查采集输入并重试。"))
	{
		Out.Status = Status;
		Out.Diagnostics.Add({ Code, EHotUpdateDiagnosticSeverity::Error, TEXT("CollectInputs"), Key, Message, Remedy });
	}

	static bool Cancelled(const FHotUpdateInputControl& Control, FHotUpdateProjectInputs& Out)
	{
		if (!Control.Cancelled())
		{
			return false;
		}
		Fail(Out, EStatus::Cancelled, TEXT("Cancelled"), TEXT("输入采集已取消。"));
		return true;
	}

	static bool WaitForRegistry(IHotUpdateProjectInputSource& Source, const FHotUpdateInputControl& Control,
		FHotUpdateProjectInputs& Out)
	{
		const double Start = FPlatformTime::Seconds();
		const auto Stop = [&]()
		{
			if (Cancelled(Control, Out))
			{
				return true;
			}
			if (!FMath::IsFinite(Control.RegistryTimeoutSeconds)
				|| FPlatformTime::Seconds() - Start >= Control.RegistryTimeoutSeconds)
			{
				Fail(Out, EStatus::RegistryTimedOut, TEXT("RegistryTimedOut"), TEXT("等待资产注册表超时。"));
				return true;
			}
			return false;
		};

		// 即使请求异步，UE 的同步 Gatherer 也可能在 Begin 内完成扫描。
		EStep Step = EStep::Begin;
		while (!Stop())
		{
			const EState State = Source.RegistryStep(Step);
			if (Stop())
			{
				return false;
			}
			if (State == EState::Ready)
			{
				return true;
			}
			if (State != EState::Gathering)
			{
				Fail(Out, EStatus::RegistryUnavailable, TEXT("RegistryUnavailable"), TEXT("资产注册表不可用。"));
				return false;
			}
			Step = EStep::Tick;
			FPlatformProcess::SleepNoStats(0.001f);
		}
		return false;
	}

	static bool ExcludeRoot(const FHotUpdateInputCandidate& Root, FHotUpdateProjectInputs& Out)
	{
		// 对照 ParsePackagingSettings：只过滤来自打包设置的直接根，之后引用仍可重新引入。
		if (Root.Reason.Origin != EHotUpdateInputOrigin::MapsToCook && Root.Reason.Origin != EHotUpdateInputOrigin::AlwaysCook)
		{
			return false;
		}
		for (const FString& Directory : Out.Rules.NeverCookDirectories)
		{
			if (FPathViews::IsParentPathOf(Directory, Root.Path))
			{
				Out.Exclusions.Add({ Root.Path, EHotUpdateInputExclusion::NeverCook, Directory });
				return true;
			}
		}
		if (Out.Rules.bSkipEditorContent && (Root.Path.Contains(TEXT("/Editor/"))
			|| Root.Path.Contains(TEXT("/EditorWidgets/")) || Root.Path.Contains(TEXT("/EditorStyle/"))))
		{
			Out.Exclusions.Add({ Root.Path, EHotUpdateInputExclusion::EditorContent, TEXT("bSkipEditorContent") });
			return true;
		}
		return false;
	}

	static bool CollectFiles(const FHotUpdateInputSelection& Selection, const FHotUpdateInputControl& Control,
		FHotUpdateProjectInputs& Out)
	{
		TMap<FString, int32> Indices;
		for (const FHotUpdateInputCandidate& Candidate : Selection.UFSFiles)
		{
			if (Cancelled(Control, Out))
			{
				return false;
			}
			if (Candidate.Path.IsEmpty())
			{
				Fail(Out, EStatus::Incomplete, TEXT("MissingFile"), TEXT("UFS 输入路径为空。"), Candidate.Reason.Rule);
				return false;
			}
			int32& Index = Indices.FindOrAdd(Candidate.Path, INDEX_NONE);
			if (Index == INDEX_NONE)
			{
				Index = Out.UFSFiles.Add({ Candidate.Path, {} });
			}
			else if (!Out.UFSFiles[Index].LocalSourcePath.Equals(Candidate.Path, ESearchCase::CaseSensitive))
			{
				// FString 键忽略大小写，不能在投影前把另一份文件的原因并进来。
				const FString* Content = Out.Mounts.Find(TEXT("/Game/"));
				FStringView Relative;
				FString Key = Content && FPathViews::TryMakeChildPathRelativeTo(Candidate.Path, *Content, Relative)
					? TEXT("/Game/") + FString(Relative) : FString(FPathViews::GetCleanFilename(Candidate.Path));
				Key.ReplaceInline(TEXT("\\"), TEXT("/"));
				Fail(Out, EStatus::Incomplete, TEXT("KeyConflict"), TEXT("UFS 输入路径存在大小写冲突。"), Key);
				return false;
			}
			Out.UFSFiles[Index].RootReasons.AddUnique(Candidate.Reason);
		}
		return true;
	}

	static bool CollectPackages(IHotUpdateProjectInputSource& Source, const FHotUpdateInputSelection& Selection,
		const FHotUpdateInputControl& Control, FHotUpdateProjectInputs& Out)
	{
		TMap<FString, TArray<FHotUpdateInputReason>> Reasons;
		TArray<FString> Pending;
		TSet<FString> Seen;
		const auto Enqueue = [&](const FString& Name)
		{
			bool bAlreadyQueued = false;
			Seen.Add(Name, &bAlreadyQueued);
			if (!bAlreadyQueued)
			{
				Pending.Add(Name);
			}
		};
		for (const auto& Root : Selection.PackageRoots)
		{
			if (Cancelled(Control, Out))
			{
				return false;
			}
			if (Root.Path.IsEmpty())
			{
				Fail(Out, EStatus::Incomplete, TEXT("MissingPackage"), TEXT("输入包名为空。"), Root.Reason.Rule);
				return false;
			}
			if (!ExcludeRoot(Root, Out))
			{
				// 只核对直接选择；不改变注册表依赖目标的去重和遍历策略。
				if (const FString* Existing = Seen.Find(Root.Path);
					Existing && !Existing->Equals(Root.Path, ESearchCase::CaseSensitive))
				{
					Fail(Out, EStatus::Incomplete, TEXT("KeyConflict"), TEXT("直接选择的包名存在大小写冲突。"), Root.Path);
					return false;
				}
				Reasons.FindOrAdd(Root.Path).AddUnique(Root.Reason);
				Enqueue(Root.Path);
			}
		}

		// 仅取得旧默认范围所需的原始直接边，不在这里构造反向索引或查询路径。
		for (int32 Index = 0; Index < Pending.Num(); ++Index)
		{
			if (Cancelled(Control, Out))
			{
				return false;
			}
			FHotUpdateInputPackage Package;
			Package.PackageName = MoveTemp(Pending[Index]);
			const FString& Name = Package.PackageName;
			Reasons.RemoveAndCopyValue(Name, Package.RootReasons);
			static_cast<FHotUpdatePackageFacts&>(Package) = Source.ReadPackage(Name);
			if (Cancelled(Control, Out))
			{
				return false;
			}
			if (Package.Kind == EHotUpdateInputPackageKind::NonFile)
			{
				Out.Exclusions.Add({ Name, EHotUpdateInputExclusion::NonFile, {} });
				if (Package.IsRoot())
				{
					Fail(Out, EStatus::Incomplete, TEXT("NonFileRoot"), TEXT("直接选中的包没有磁盘文件。"), Name);
				}
				continue;
			}
			if (Package.bDirty)
			{
				Fail(Out, EStatus::Incomplete, TEXT("DirtyPackage"), TEXT("相关资源尚未保存。"), Name, TEXT("请先保存该包后重新采集。"));
			}
			else if (Package.LocalSourcePath.IsEmpty())
			{
				Fail(Out, EStatus::Incomplete, TEXT("MissingPackage"), TEXT("找不到包的源文件。"), Name);
			}
			else if (!Package.bDependenciesComplete)
			{
				Fail(Out, EStatus::Incomplete, TEXT("DependencyQueryFailed"), TEXT("未能完整查询包的直接依赖。"), Name);
			}
			else if (Out.Rules.bIncludeDependencies)
			{
				for (const FString& Target : Package.HardDependencies)
				{
					Enqueue(Target);
				}
				for (const FString& Target : Package.SoftDependencies)
				{
					Enqueue(Target);
				}
			}
			if (Package.Kind == EHotUpdateInputPackageKind::External && !Package.IsRoot())
			{
				Out.Exclusions.Add({ Name, EHotUpdateInputExclusion::External, {} });
				Out.TraversalOnly.Add(MoveTemp(Package));
			}
			else
			{
				Out.Packages.Add(MoveTemp(Package));
			}
		}
		return Out.Diagnostics.IsEmpty();
	}
}

FHotUpdateProjectInputs FHotUpdateProjectInputCollector::Collect(IHotUpdateProjectInputSource& Source,
	const FHotUpdateInputControl& Control)
{
	using namespace HotUpdateInputCollector;
	FHotUpdateProjectInputs Result;
	if (!IsInGameThread())
	{
		Fail(Result, EStatus::WrongThread, TEXT("WrongThread"), TEXT("必须在游戏线程采集项目输入。"));
		return Result;
	}
	if (!WaitForRegistry(Source, Control, Result))
	{
		return Result;
	}
	FHotUpdateInputSelection Selection;
	FHotUpdateDiagnostic Error;
	const bool bRead = Source.ReadSelection(Selection, Control, Error);
	if (Cancelled(Control, Result))
	{
		return Result;
	}
	if (!bRead)
	{
		if (Error.Code.IsNone())
		{
			Fail(Result, EStatus::Incomplete, TEXT("SelectionFailed"), TEXT("未能完整读取项目输入。"));
		}
		else
		{
			Result.Diagnostics.Add(MoveTemp(Error));
		}
		return Result;
	}
	Result.Mounts = MoveTemp(Selection.Mounts);
	Result.Rules = MoveTemp(Selection.Rules);
	if (!CollectFiles(Selection, Control, Result) || !CollectPackages(Source, Selection, Control, Result))
	{
		return Result;
	}
	const auto FinalState = Source.RegistryStep(EStep::Check);
	if (Cancelled(Control, Result))
	{
		return Result;
	}
	if (FinalState != EState::Ready)
	{
		Fail(Result, EStatus::RegistryUnavailable, TEXT("RegistryChanged"), TEXT("采集期间资产注册表状态已改变。"));
		return Result;
	}
	// 保持选区与枚举结果独立；原始顺序不参与后续的规则比较。
	Result.Rules.MapsToCook.Sort();
	Result.Rules.AlwaysCookDirectories.Sort();
	Result.Rules.StageAsUFSDirectories.Sort();
	Result.Rules.AdditionalDirectories.Sort();
	Result.Rules.NeverCookDirectories.Sort();
	Result.Status = !Result.Packages.IsEmpty() ? EStatus::Ready : !Result.UFSFiles.IsEmpty() ? EStatus::UFSOnly : EStatus::Empty;
	return Result;
}
