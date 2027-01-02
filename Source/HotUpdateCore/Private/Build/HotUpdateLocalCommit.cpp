// Copyright czm. All Rights Reserved.

#include "Build/HotUpdateLocalCommit.h"

#include "Build/HotUpdateLocalCommitInternal.h"
#include "Containers/Set.h"
#include "Core/HotUpdateTypes.h"
#include "Misc/Paths.h"

namespace HotUpdateLocal
{
	using FState = FHotUpdateLocalCommitState;
	using FSnapshot = FHotUpdateRegistrySnapshot;

	bool Error(FDiagnostics& Out, FName Code, const FString& Key, const TCHAR* Message)
	{
		Out.Add({ Code, EHotUpdateDiagnosticSeverity::Error, TEXT("LocalCommit"), Key, Message,
			Code == TEXT("TargetExists") ? TEXT("请使用新版本，或先通过受保护的版本清理流程处理旧目标。")
			: TEXT("保留现场，核对提交记录、注册表和输出归属后重试；不要直接覆盖已有内容。") });
		return false;
	}

	static bool CanWrite(const FHotUpdateBuildContext& Context, const FHotUpdateBuildWorkspace* Workspace,
		bool bRightStep, FDiagnostics& Out)
	{
		if (!Workspace || !Workspace->HasWriteAccess(Context) || !Directory(Context.ResolvedPaths.WorkingDirectory))
		{
			return Error(Out, TEXT("NoWriteAccess"), {}, TEXT("本轮未取得项目写权或工作目录已被替换。"));
		}
		if (!bRightStep) return Error(Out, TEXT("InvalidCommitState"), {}, TEXT("提交调用与当前执行阶段不符。"));
		const FHotUpdateBuildPaths Paths(Workspace->GetProjectRoot() / TEXT("Saved"));
		return Directory(Paths.GetBuildRootDir())
			|| Error(Out, TEXT("CommitNotWritable"), Paths.GetBuildRootDir(), TEXT("构建目录不可用或存在重定向。"));
	}

	static bool Exact(const FString& A, const FString& B)
	{
		return A.Equals(B, ESearchCase::CaseSensitive);
	}

	static bool FinalFile(const FTransaction& Tx, const FString& Path, int64 Size = -1)
	{
		for (const auto& Root : Tx.Outputs)
		{
			if (!Path.StartsWith(Root.Final + TEXT("/"), ESearchCase::CaseSensitive)) continue;
			const FString Relative = Path.Mid(Root.Final.Len() + 1);
			return Root.Entries.ContainsByPredicate([&](const FEntry& File)
			{
				return File.Size > 0 && (Size < 0 || File.Size == Size) && Exact(File.Relative, Relative);
			});
		}
		return false;
	}

	static bool ValidArtifacts(const FTransaction& Tx, FHotUpdateBuildArtifacts& Artifacts)
	{
		const auto& Output = Tx.Outputs[0];
		const auto& Version = Tx.Outputs.Last();
		if (Artifacts.OutputDirectory.IsEmpty()) Artifacts.OutputDirectory = Output.Final;
		if (!Exact(Artifacts.OutputDirectory, Output.Final) || Artifacts.AssetCount < 0 || Artifacts.ContainerSize < 0) return false;
		if (Tx.Registers())
		{
			const FString Files = Version.Final / TEXT("filemanifest.json");
			const FString Manifest = Version.Final / TEXT("manifest.json");
			if (Artifacts.FileManifestPath.IsEmpty()) Artifacts.FileManifestPath = Files;
			if (Artifacts.ManifestPath.IsEmpty()) Artifacts.ManifestPath = Manifest;
			if (!Exact(Artifacts.FileManifestPath, Files) || !Exact(Artifacts.ManifestPath, Manifest)
				|| !FinalFile(Tx, Files) || !FinalFile(Tx, Manifest)) return false;
		}
		else if (!Artifacts.FileManifestPath.IsEmpty() || !Artifacts.ManifestPath.IsEmpty()) return false;
		const FString& Primary = Artifacts.PrimaryContainerPath;
		if (Primary.IsEmpty())
		{
			if (Tx.Kind != EKind::Base) return false;
		}
		else if (!FinalFile(Tx, Primary) || (!Primary.EndsWith(TEXT(".pak")) && !Primary.EndsWith(TEXT(".utoc")))
			|| (Tx.Kind == EKind::Patch && !Primary.StartsWith(Version.Final / TEXT("Paks/"), ESearchCase::CaseSensitive))) return false;
		if (!Artifacts.ExecutablePath.IsEmpty() && (Tx.Kind != EKind::Base || !FinalFile(Tx, Artifacts.ExecutablePath))) return false;
		if (!Artifacts.DataContainerPath.IsEmpty() && !FinalFile(Tx, Artifacts.DataContainerPath)) return false;
		for (const auto& File : Artifacts.Files)
		{
			if (File.Size < 0 || !FinalFile(Tx, File.Path, File.Size)) return false;
		}
		return true;
	}

	static bool ReadStage(FTransaction& Tx, const TArray<FString>& Expected, FDiagnostics& Out)
	{
		// 非预期文件没有所有权，即使能算出哈希也不能纳入本轮发布或回滚。
		TSet<FString> Remaining;
		for (const auto& Path : Expected)
		{
			if (Remaining.Contains(Path)) return Error(Out, TEXT("InvalidCommitFiles"), Path, TEXT("输入重复或存在大小写冲突。"));
			Remaining.Add(Path);
		}
		for (auto& Root : Tx.Outputs)
		{
			if (!Capture(Root, false, true, Out)) return false;
			TSet<FString> Parents;
			for (const auto& Entry : Root.Entries)
			{
				const FString Parent = FPaths::GetPath(Entry.Relative);
				if (!Parent.IsEmpty()) Parents.Add(Parent);
			}
			for (const auto& File : Root.Entries)
			{
				const FString Path = Root.Stage / File.Relative;
				const FString* Found = Remaining.Find(Path);
				// 非空父目录由其全部子项证明；空目录不能悄悄跟着改名。
				if (File.Size < 0 && !Found && Parents.Contains(File.Relative)) continue;
				if (!Found || !Exact(*Found, Path))
				{
					return Error(Out, TEXT("UnexpectedCommitFile"), Path, TEXT("暂存中有生成器未确认的文件。"));
				}
				Remaining.Remove(Path);
			}
		}
		if (Remaining.Num() != 0)
		{
			return Error(Out, TEXT("MissingCommitFile"), *Remaining.CreateConstIterator(), TEXT("暂存缺少已验证的预期文件。"));
		}
		return true;
	}

	static bool MatchesCandidate(const FTransaction& Tx, const FSnapshot& Actual)
	{
		return Exact(Actual.Digest, Tx.Candidate) && Actual.Records.ContainsByPredicate([&](const FHotUpdateRegistryRecord& Row)
		{
			return Row.Kind == Tx.Kind && Row.Platform == Tx.Platform && Exact(Row.VersionString, Tx.Version)
				&& Exact(Row.FileManifestPath, Tx.Outputs.Last().Final / TEXT("filemanifest.json"))
				&& (Row.UtocPath.IsEmpty() ? Tx.Kind == EKind::Base : FinalFile(Tx, Row.UtocPath));
		});
	}

	static bool CheckRegistry(const FTransaction& Tx, const FHotUpdateBuildPaths& Paths, bool bCandidate, FDiagnostics& Out,
		FSnapshot* ReadBack = nullptr)
	{
		if (!Tx.Registers()) return true;
		FSnapshot Actual;
		if (!HotUpdateRegistry::Read(Paths, Actual, Out)) return false;
		if (bCandidate ? !MatchesCandidate(Tx, Actual) : !Exact(Actual.Digest, Tx.Original))
		{
			return Error(Out, TEXT("RegistryChanged"), Tx.Run, TEXT("注册表与预期摘要或版本路径不符，已停止自动操作。"));
		}
		if (ReadBack) *ReadBack = MoveTemp(Actual);
		return true;
	}

	static bool Complete(FTransaction& Tx, const FHotUpdateBuildPaths& Paths, FDiagnostics& Out, FSnapshot* ReadBack)
	{
		if (!CheckAll(Tx, Tx.Outputs.Num(), Out) || !CheckRegistry(Tx, Paths, true, Out, ReadBack)
			|| !Advance(Tx, EPhase::Done, Out)) return false;
		ReleaseHolder(Tx, Out);
		return true;
	}

	// 原表仍然生效时，逆序移回各自原先独占的暂存位置，绝不递归删除。
	// 每次改名前重查所有根，不能先撤回第一个、再发现另一个目录已经被用户修改。
	static bool Isolate(const FState& State, FTransaction& Tx, const FHotUpdateBuildPaths& Paths,
		int32 FinalCount, FDiagnostics& Out, FSnapshot* ReadBack = nullptr)
	{
		if (!CheckAll(Tx, FinalCount, Out) || !CheckRegistry(Tx, Paths, false, Out, ReadBack)
			|| (Tx.Phase != EPhase::RollingBack && !Advance(Tx, EPhase::RollingBack, Out))) return false;
		while (FinalCount > 0)
		{
			const int32 I = FinalCount - 1;
			const auto& Item = Tx.Outputs[I];
			if (State.Checkpoint(EPoint::BeforeRollback, I, Out) != EFault::None || !CheckAll(Tx, FinalCount, Out)
				|| !CheckRegistry(Tx, Paths, false, Out) || !VerifyJournal(Tx, Out)) return false;
			if (!RenameExclusive(Item.Final, Item.Stage, Item.Id, true))
			{
				return Error(Out, TEXT("CommitRollbackFailed"), Item.Final, TEXT("无法隔离本轮目录，保留现场及未完成记录。"));
			}
			--FinalCount;
			if (State.Checkpoint(EPoint::AfterRollback, I, Out) != EFault::None) return false;
		}
		return CheckAll(Tx, 0, Out) && CheckRegistry(Tx, Paths, false, Out) && Advance(Tx, EPhase::Isolated, Out);
	}

	static bool RecoverPending(const FState& State, const FHotUpdateBuildPaths& Paths,
		FHotUpdateBuildWorkspace& Workspace, FDiagnostics& Out)
	{
		FTransaction Tx;
		int32 FinalCount;
		if (!LoadPending(Paths, Workspace, Tx, FinalCount, Out)) return false;
		if (Tx.Run.IsEmpty()) return true;
		const bool bAll = FinalCount == Tx.Outputs.Num();
		bool bCommitted = !Tx.Registers() && bAll && Tx.Phase == EPhase::Publishing;
		if (Tx.Registers())
		{
			FSnapshot Actual;
			if (!HotUpdateRegistry::Read(Paths, Actual, Out)) return false;
			const bool bReplacing = Tx.Phase == EPhase::Registering || Tx.Phase == EPhase::Registered;
			bCommitted = bAll && bReplacing && MatchesCandidate(Tx, Actual);
			if (!bCommitted && (!Exact(Actual.Digest, Tx.Original) || Tx.Phase == EPhase::Registered || (bReplacing && !bAll)))
			{
				return Error(Out, TEXT("CommitRecoveryConflict"), Tx.Journal(), TEXT("注册表、提交阶段及产物无法相互印证。"));
			}
		}
		if (bCommitted ? !Complete(Tx, Paths, Out, nullptr) : !Isolate(State, Tx, Paths, FinalCount, Out)) return false;
		Out.Add({ bCommitted ? FName(TEXT("CommitRecovered")) : FName(TEXT("CommitIsolated")),
			EHotUpdateDiagnosticSeverity::Info, TEXT("LocalCommit"), Tx.Run,
			bCommitted ? TEXT("已确认上轮本地提交，未重复注册。") : TEXT("上轮未提交的目录已隔离，可使用原目标重试。"),
			Tx.Journal() });
		return true;
	}

	static bool Publish(FState& State, const FHotUpdateBuildPaths& Paths, FDiagnostics& Out, FSnapshot* ReadBack)
	{
		auto& Tx = State.Tx;
		if (!CheckRegistry(Tx, Paths, false, Out) || !CheckAll(Tx, 0, Out) || !SavePending(Tx, Out)) return false;
		for (int32 I = 0; I < Tx.Outputs.Num(); ++I)
		{
			const auto& Item = Tx.Outputs[I];
			EFault Fault = State.Checkpoint(EPoint::BeforeRename, I, Out);
			if (Fault == EFault::Interrupt) return false;
			if (Fault == EFault::Fail || !CheckAll(Tx, I, Out) || !CheckRegistry(Tx, Paths, false, Out)
				|| !VerifyJournal(Tx, Out) || !RenameExclusive(Item.Stage, Item.Final, Item.Id, true))
			{
				Error(Out, TEXT("CommitRenameFailed"), Item.Final, TEXT("目录未能按顺序独占改名。"));
				Isolate(State, Tx, Paths, I, Out, ReadBack);
				return false;
			}
			Fault = State.Checkpoint(EPoint::AfterRename, I, Out);
			if (Fault != EFault::None)
			{
				if (Fault == EFault::Fail) Isolate(State, Tx, Paths, I + 1, Out, ReadBack);
				return false;
			}
		}

		if (Tx.Registers())
		{
			if (!Advance(Tx, EPhase::Registering, Out)) return false;
			const EFault Before = State.Checkpoint(EPoint::BeforeReplace, INDEX_NONE, Out);
			if (Before == EFault::Interrupt || !CheckAll(Tx, Tx.Outputs.Num(), Out) || !VerifyJournal(Tx, Out)
				|| !CheckRegistry(Tx, Paths, false, Out)) return false;
			FSnapshot Actual;
			const bool bReplaced = Before != EFault::Fail
				&& HotUpdateRegistry::Replace(Paths, State.Original, State.Candidate, Actual, Out);
			const EFault After = State.Checkpoint(EPoint::AfterReplace, INDEX_NONE, Out);
			if (After == EFault::Interrupt) return false;
			if (!bReplaced || After == EFault::Fail || !MatchesCandidate(Tx, Actual))
			{
				// 返回异常不是“没写过”的证据。K3 本次仍报失败；只在原件及所有目录均可证明时撤回。
				Error(Out, TEXT("CommitReplaceFailed"), Tx.Journal(), TEXT("替换或读回未获确认，重新读取实际注册表判定。"));
				FSnapshot Current;
				if (!HotUpdateRegistry::Read(Paths, Current, Out) || !CheckAll(Tx, Tx.Outputs.Num(), Out)) return false;
				if (Exact(Current.Digest, Tx.Original)) Isolate(State, Tx, Paths, Tx.Outputs.Num(), Out, ReadBack);
				else if (MatchesCandidate(Tx, Current))
				{
					if (ReadBack) *ReadBack = MoveTemp(Current);
					Advance(Tx, EPhase::Registered, Out); // 供下次补记完成，不再发布或撤回。
				}
				else Error(Out, TEXT("CommitRecoveryConflict"), Tx.Journal(), TEXT("当前表既不是原件也不是候选表。"));
				return false;
			}
			if (!Advance(Tx, EPhase::Registered, Out)) return false;
		}
		if (State.Checkpoint(EPoint::BeforeFinish, INDEX_NONE, Out) != EFault::None) return false;
		return Complete(Tx, Paths, Out, ReadBack);
	}
}

EHotUpdateCommitFault FHotUpdateLocalCommitState::Checkpoint(EHotUpdateCommitPoint Point, int32 Index,
	TArray<FHotUpdateDiagnostic>& Out) const
{
#if WITH_DEV_AUTOMATION_TESTS
	if (Hook)
	{
		const auto Fault = Hook(Point, Index);
		if (Fault != EHotUpdateCommitFault::None)
		{
			HotUpdateLocal::Error(Out, TEXT("InjectedCommitFault"), LexToString(int32(Point)), TEXT("测试断点中止本地提交。"));
		}
		return Fault;
	}
#endif
	return EHotUpdateCommitFault::None;
}

#if WITH_DEV_AUTOMATION_TESTS
void FHotUpdateLocalCommit::SetTestHook(FHotUpdateBuildContext& Context,
	TFunction<EHotUpdateCommitFault(EHotUpdateCommitPoint, int32)> Hook)
{
	if (!Context.LocalCommit) Context.LocalCommit = MakeShared<FHotUpdateLocalCommitState>();
	Context.LocalCommit->Hook = MoveTemp(Hook);
}
#endif

bool FHotUpdateLocalCommit::Recover(FHotUpdateBuildContext& Context, TArray<FHotUpdateDiagnostic>& Diagnostics)
{
	using namespace HotUpdateLocal;
	if (!CanWrite(Context, Context.Workspace, !Context.bInCommitStep
		&& (!Context.LocalCommit || Context.LocalCommit->Tx.Run.IsEmpty()), Diagnostics)) return false;
	if (!Context.LocalCommit) Context.LocalCommit = MakeShared<FState>();
	const FHotUpdateBuildPaths Paths(Context.Workspace->GetProjectRoot() / TEXT("Saved"));
	return RecoverPending(*Context.LocalCommit, Paths, *Context.Workspace, Diagnostics);
}

bool FHotUpdateLocalCommit::Begin(FHotUpdateBuildContext& Context, FHotUpdateLocalCommitPaths& Out,
	TArray<FHotUpdateDiagnostic>& Diagnostics, FHotUpdateCommitSpace Space)
{
	using namespace HotUpdateLocal;
	Out = {};
	if (!Recover(Context, Diagnostics)) return false;
	const auto& Request = *Context.Request;
	const FHotUpdateBuildPaths Paths(Context.Workspace->GetProjectRoot() / TEXT("Saved"));
	auto& State = *Context.LocalCommit;
	auto& Tx = State.Tx;
	Tx.Run = Context.RunId.ToString(EGuidFormats::Digits);
	Tx.Version = Request.TargetVersion;
	Tx.Kind = Request.Kind;
	Tx.Platform = Request.Platform;
	Tx.Texture = Request.TextureFormat;
	if (!Tx.Resolve(Paths, Request.OutputRoot, Diagnostics)) return false;
	if (Tx.Kind == EKind::Patch)
	{
		const auto Parent = FHotUpdateVersionInfo::FromString(Request.ParentVersion);
		if (!Parent.bIsValid || !(FHotUpdateVersionInfo::FromString(Tx.Version) > Parent))
		{
			return HotUpdateLocal::Error(Diagnostics, TEXT("InvalidVersionOrder"), Tx.Version, TEXT("补丁目标必须高于有效的直接基准。"));
		}
	}
	for (const auto& Item : Tx.Outputs)
	{
		if (!Context.Workspace->LockOutput(Item.Root, Diagnostics)) return false;
	}
	if (Tx.Registers())
	{
		if (!HotUpdateRegistry::Read(Paths, State.Original, Diagnostics)) return false;
		Tx.Original = State.Original.Digest;
		if (State.Original.Contains(Tx.Version, Tx.Platform))
		{
			return HotUpdateLocal::Error(Diagnostics, TEXT("TargetExists"), Tx.Version, TEXT("同版本同平台已有注册记录。"));
		}
	}
	if (!Stage(Tx, Paths, Space, Diagnostics)
		|| State.Checkpoint(EPoint::StagingReady, INDEX_NONE, Diagnostics) != EFault::None) return false;
	State.bStaging = true;
	Out.StagedOutput = Tx.Outputs[0].Stage;
	Out.FinalOutput = Tx.Outputs[0].Final;
	if (Tx.Registers())
	{
		Out.StagedVersion = Tx.Outputs.Last().Stage;
		Out.FinalVersion = Tx.Outputs.Last().Final;
		Context.ResolvedPaths.VersionDirectory = Out.FinalVersion;
	}
	return true;
}

bool FHotUpdateLocalCommit::Prepare(FHotUpdateBuildContext& Context, const TArray<FString>& ExpectedStagedFiles,
	TArray<FHotUpdateDiagnostic>& Diagnostics)
{
	using namespace HotUpdateLocal;
	if (!CanWrite(Context, Context.Workspace, !Context.bInCommitStep && Context.LocalCommit
		&& Context.LocalCommit->bStaging, Diagnostics)) return false;
	auto& State = *Context.LocalCommit;
	State.bStaging = false;
	auto& Tx = State.Tx;
	if (!ReadStage(Tx, ExpectedStagedFiles, Diagnostics)) return false;
	State.Artifacts = Context.Artifacts;
	if (!ValidArtifacts(Tx, State.Artifacts))
	{
		return HotUpdateLocal::Error(Diagnostics, TEXT("InvalidCommitArtifacts"), Tx.Run, TEXT("缺少清单、容器或产物没有指向已验证的最终文件。"));
	}
	if (Tx.Registers())
	{
		const FHotUpdateBuildPaths Paths(Context.Workspace->GetProjectRoot() / TEXT("Saved"));
		if (!CheckRegistry(Tx, Paths, false, Diagnostics)) return false;
		FHotUpdateRegistryRecord Row;
		Row.VersionString = Tx.Version;
		Row.Platform = Tx.Platform;
		Row.Kind = Tx.Kind;
		if (Tx.Kind == EKind::Patch) Row.BaseVersion = Context.Request->ParentVersion;
		Row.CreatedTime = FDateTime::UtcNow();
		Row.FileManifestPath = State.Artifacts.FileManifestPath;
		Row.UtocPath = State.Artifacts.PrimaryContainerPath;
		Row.AssetCount = State.Artifacts.AssetCount;
		Row.PackageSize = State.Artifacts.ContainerSize;
		if (!HotUpdateRegistry::Prepare(State.Original, Row, State.Candidate, Diagnostics)) return false;
		Tx.Candidate = State.Candidate.Digest;
	}
	if (State.Checkpoint(EPoint::Prepared, INDEX_NONE, Diagnostics) != EFault::None) return false;
	State.bPrepared = true;
	return true;
}

FHotUpdateStepResult FHotUpdateLocalCommit::Commit(FHotUpdateBuildContext& Context,
	TFunctionRef<bool(TArray<FHotUpdateDiagnostic>&)> Revalidate, FHotUpdateRegistrySnapshot* ReadBack)
{
	using namespace HotUpdateLocal;
	FHotUpdateStepResult Result;
	if (!CanWrite(Context, Context.Workspace, Context.bInCommitStep && Context.LocalCommit
		&& Context.LocalCommit->bPrepared && !Context.LocalCommit->bAttempted, Result.Diagnostics)) return Result;
	auto& State = *Context.LocalCommit;
	State.bAttempted = true;
	if (!Revalidate(Result.Diagnostics) || Result.Diagnostics.ContainsByPredicate([](const FHotUpdateDiagnostic& Item)
		{ return Item.Severity == EHotUpdateDiagnosticSeverity::Error; }))
	{
		HotUpdateLocal::Error(Result.Diagnostics, TEXT("PlanStale"), State.Tx.Run, TEXT("提交前的输入复核未通过，请重新分析。"));
		return Result;
	}
	const FHotUpdateBuildPaths Paths(Context.Workspace->GetProjectRoot() / TEXT("Saved"));
	if (!CanWrite(Context, Context.Workspace, true, Result.Diagnostics)
		|| !Publish(State, Paths, Result.Diagnostics, ReadBack)) return Result;
	Context.Artifacts = MoveTemp(State.Artifacts);
	Result.Action = EHotUpdateStepAction::Continue;
	Result.bCommitted = true;
	return Result;
}
