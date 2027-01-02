// Copyright czm. All Rights Reserved.

#include "Snapshot/SourceSnapshot.h"
#include "Algo/Unique.h"
#include "Assets/SourcePaths.h"
#include "Misc/Paths.h"
#include "Snapshot/SourceFileReader.h"

namespace HotUpdateSnapshot
{
	using EStatus = EHotUpdateInputStatus;

	bool Fail(FHotUpdateSourceSnapshot& Out, FName Code, const FString& Key, const TCHAR* Message)
	{
		if (Code == TEXT("Cancelled"))
		{
			Out.Status = EStatus::Cancelled;
		}
		Out.Diagnostics.Add({ Code, EHotUpdateDiagnosticSeverity::Error, TEXT("SourceSnapshot"), Key, Message,
			TEXT("请检查源文件、挂载和选择范围后重新采集。") });
		return false;
	}

	bool Cancelled(FHotUpdateSourceSnapshot& Out, const FHotUpdateSnapshotControl& Control)
	{
		if (!Control.Cancelled())
		{
			return false;
		}
		Fail(Out, TEXT("Cancelled"), {}, TEXT("源快照扫描已取消。"));
		return true;
	}

	static bool ProjectNode(const FHotUpdateInputPackage& Package, FHotUpdateSourceNode& Node, FHotUpdateSourceSnapshot& Out)
	{
		Node.Key = Package.PackageName;
		if (!NormalizePackage(Node.Key))
		{
			return Fail(Out, TEXT("UnmappedPath"), TEXT("Package"), TEXT("输入长包名为空或无效。"));
		}
		if (Package.bDirty || !Package.bDependenciesComplete || Package.Kind == EHotUpdateInputPackageKind::NonFile)
		{
			return Fail(Out, TEXT("IncompleteScan"), Node.Key, TEXT("包未保存、非磁盘包或依赖扫描未完成。"));
		}
		const auto AddEdges = [&](const TArray<FString>& Names, EHotUpdateSourceRelation Relation)
		{
			for (FString Name : Names)
			{
				if (!NormalizePackage(Name))
				{
					return Fail(Out, TEXT("UnmappedPath"), Node.Key, TEXT("直接依赖目标不是有效的长包名。"));
				}
				Node.DirectDependencies.Add({ MoveTemp(Name), Relation });
			}
			return true;
		};
		if (!AddEdges(Package.HardDependencies, EHotUpdateSourceRelation::Hard)
			|| !AddEdges(Package.SoftDependencies, EHotUpdateSourceRelation::Soft))
		{
			return false;
		}
		Node.DirectDependencies.Sort([](const auto& A, const auto& B)
		{
			const int32 Order = A.TargetKey.Compare(B.TargetKey, ESearchCase::CaseSensitive);
			return Order != 0 ? Order < 0 : A.Relation < B.Relation;
		});
		Node.DirectDependencies.SetNum(Algo::Unique(Node.DirectDependencies));
		Node.bDependenciesComplete = true;
		return true;
	}

	static bool ProjectInputs(const FHotUpdateProjectInputs& Inputs, const FHotUpdateSnapshotControl& Control,
		FHotUpdateSourceSnapshot& Out)
	{
		FSourcePaths Paths;
		FString ProblemRoot;
		if (const FName Error = Paths.Initialize(Inputs.Mounts, ProblemRoot); !Error.IsNone())
		{
			return Fail(Out, Error, ProblemRoot, TEXT("冻结的挂载根无效或存在冲突。"));
		}
		TMap<FString, int32> Indices;
		const auto AddEntry = [&](FHotUpdateSourceEntry&& Entry)
		{
			if (const FName Error = Paths.Project(Entry); !Error.IsNone())
			{
				const FString Key = Entry.Key.IsEmpty() ? FPaths::GetCleanFilename(Entry.LocalSourcePath) : Entry.Key;
				return Fail(Out, Error, Key, TEXT("源文件不能唯一映射到允许的挂载路径。"));
			}
			for (auto& Reason : Entry.SelectionReasons)
			{
				if (!Reason.Rule.IsEmpty() && !NormalizeDirectory(Reason.Rule))
				{
					return Fail(Out, TEXT("UnmappedPath"), Entry.Key, TEXT("选择原因不是虚拟路径。"));
				}
			}
			Entry.bSelectionKnown = true;
			// 旧清单只有路径列，即使 Kind 不同也不允许两个记录共用一个键。
			if (const int32* Index = Indices.Find(Entry.Key))
			{
				auto& Previous = Out.Entries[*Index];
				if (Previous.Kind != Entry.Kind || !Previous.Key.Equals(Entry.Key, ESearchCase::CaseSensitive)
					|| !Previous.ClassPath.Equals(Entry.ClassPath, ESearchCase::CaseSensitive)
					|| Previous.DirectDependencies != Entry.DirectDependencies)
				{
					return Fail(Out, TEXT("KeyConflict"), Entry.Key, TEXT("同名键的大小写、类型或依赖事实冲突。"));
				}
				if (!Previous.LocalSourcePath.Equals(Entry.LocalSourcePath, ESearchCase::CaseSensitive))
				{
					return Fail(Out, TEXT("SourceConflict"), Entry.Key, TEXT("同一键对应多个源文件。"));
				}
				Previous.SelectionReasons.Append(MoveTemp(Entry.SelectionReasons));
			}
			else
			{
				const int32 NewIndex = Out.Entries.Add(MoveTemp(Entry));
				Indices.Add(Out.Entries[NewIndex].Key, NewIndex);
			}
			return true;
		};
		for (const auto& Package : Inputs.Packages)
		{
			FHotUpdateSourceEntry Entry;
			if (Cancelled(Out, Control) || !ProjectNode(Package, Entry, Out))
			{
				return false;
			}
			Entry.ClassPath = Package.ClassPath;
			if (!Entry.ClassPath.IsEmpty() && !NormalizeDirectory(Entry.ClassPath))
			{
				return Fail(Out, TEXT("UnmappedPath"), Entry.Key, TEXT("资源类路径无效。"));
			}
			Entry.LocalSourcePath = Package.LocalSourcePath;
			Entry.SelectionReasons = Package.RootReasons;
			if (!AddEntry(MoveTemp(Entry)))
			{
				return false;
			}
		}
		for (const auto& File : Inputs.UFSFiles)
		{
			FHotUpdateSourceEntry Entry;
			Entry.Kind = EHotUpdateSourceKind::UFS;
			Entry.LocalSourcePath = File.LocalSourcePath;
			Entry.SelectionReasons = File.RootReasons;
			Entry.bDependenciesComplete = true;
			if (Cancelled(Out, Control) || !AddEntry(MoveTemp(Entry)))
			{
				return false;
			}
		}
		for (const auto& Package : Inputs.TraversalOnly)
		{
			FHotUpdateSourceNode& Node = Out.TraversalOnly.AddDefaulted_GetRef();
			if (Cancelled(Out, Control) || !ProjectNode(Package, Node, Out))
			{
				return false;
			}
			if (Indices.Contains(Node.Key) || Package.IsRoot() || Package.Kind != EHotUpdateInputPackageKind::External)
			{
				return Fail(Out, TEXT("KeyConflict"), Node.Key, TEXT("只遍历的外部包与入选项或其他节点冲突。"));
			}
			Indices.Add(Node.Key, INDEX_NONE);
		}
		Out.Exclusions = Inputs.Exclusions;
		for (auto& Exclusion : Out.Exclusions)
		{
			if (!NormalizePackage(Exclusion.PackageName) || (!Exclusion.Rule.IsEmpty()
				&& Exclusion.Rule != TEXT("bSkipEditorContent") && !NormalizeDirectory(Exclusion.Rule)))
			{
				return Fail(Out, TEXT("UnmappedPath"), TEXT("Exclusion"), TEXT("排除项含无效的包名或规则。"));
			}
		}
		return true;
	}

	static void SortSnapshot(FHotUpdateSourceSnapshot& Out)
	{
		const auto ByKey = [](const FHotUpdateSourceNode& A, const FHotUpdateSourceNode& B)
		{
			return A.Key.Compare(B.Key, ESearchCase::CaseSensitive) < 0;
		};
		Out.Entries.Sort(ByKey);
		Out.TraversalOnly.Sort(ByKey);
		for (auto& Entry : Out.Entries)
		{
			Entry.SelectionReasons.Sort([](const auto& A, const auto& B)
			{
				return A.Origin != B.Origin ? A.Origin < B.Origin : A.Rule.Compare(B.Rule, ESearchCase::CaseSensitive) < 0;
			});
			Entry.SelectionReasons.SetNum(Algo::Unique(Entry.SelectionReasons));
		}
		Out.Exclusions.Sort([](const auto& A, const auto& B)
		{
			const int32 Order = A.PackageName.Compare(B.PackageName, ESearchCase::CaseSensitive);
			if (Order != 0)
			{
				return Order < 0;
			}
			return A.Reason != B.Reason ? A.Reason < B.Reason : A.Rule.Compare(B.Rule, ESearchCase::CaseSensitive) < 0;
		});
	}

	FHotUpdateSourceSnapshot Build(const FHotUpdateBuildRequest& Request, const FHotUpdateProjectInputs& Inputs,
		FSourceFileReader& Files, const FHotUpdateSnapshotControl& Control)
	{
		FHotUpdateSourceSnapshot Out;
		Out.Version = Request.TargetVersion;
		Out.Platform = Request.Platform;
		Out.TextureFormat = Request.TextureFormat;
		Out.AssetFormat = Request.Container.Mode;
		Out.Diagnostics = Inputs.Diagnostics;
		const bool bInputError = Inputs.Diagnostics.ContainsByPredicate([](const auto& Diagnostic)
		{
			return Diagnostic.Severity == EHotUpdateDiagnosticSeverity::Error;
		});
		if (!Inputs.IsComplete() || bInputError)
		{
			Out.Status = Inputs.IsComplete() ? EStatus::Incomplete : Inputs.Status;
			if (!bInputError)
			{
				Fail(Out, Inputs.Status == EStatus::Cancelled ? TEXT("Cancelled") : TEXT("IncompleteScan"), {},
					TEXT("输入采集未完成，不能建立源快照。"));
			}
			return Out;
		}
		if (Cancelled(Out, Control))
		{
			return Out;
		}
		const EStatus Expected = !Inputs.Packages.IsEmpty() ? EStatus::Ready
			: !Inputs.UFSFiles.IsEmpty() ? EStatus::UFSOnly : EStatus::Empty;
		if (Inputs.Status != Expected || Out.Version.Contains(TEXT(":")) || Out.Version.Contains(TEXT("/"))
			|| Out.Version.Contains(TEXT("\\")))
		{
			Fail(Out, TEXT("IncompleteScan"), {}, TEXT("采集状态与输入集合不符或版本含路径。"));
			return Out;
		}
		if (ProjectInputs(Inputs, Control, Out))
		{
			SortSnapshot(Out);
			Out.ScopeDigest = Out.ComputeScopeDigest(Inputs.Rules);
			if (Out.ScopeDigest.IsEmpty())
			{
				Fail(Out, TEXT("UnmappedPath"), TEXT("Scope"), TEXT("收集规则含无效路径。"));
			}
			else if (Files.ReadFiles(Out, Control) && !Cancelled(Out, Control))
			{
				Out.Status = Inputs.Status;
				return Out;
			}
		}
		// 不暴露部分文件或尚未写入大小/哈希的占位记录。
		Out.Entries.Reset();
		Out.TraversalOnly.Reset();
		Out.Exclusions.Reset();
		return Out;
	}
}

FHotUpdateSourceSnapshot FHotUpdateSourceSnapshotBuilder::Build(const FHotUpdateBuildRequest& Request,
	const FHotUpdateProjectInputs& Inputs, const FHotUpdateSnapshotControl& Control)
{
	HotUpdateSnapshot::FSourceFileReader Files;
	return HotUpdateSnapshot::Build(Request, Inputs, Files, Control);
}
