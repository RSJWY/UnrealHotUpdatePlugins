// Copyright czm. All Rights Reserved.

#include "Build/HotUpdateBuildService.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Algo/Count.h"
#include "Containers/StringConv.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "Misc/AutomationTest.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "Tests/HotUpdatePipelineTestTrace.h"
#include <filesystem>

namespace HotUpdateWorkspaceTests
{
	using EMode = EHotUpdateRunMode;
	using EStatus = EHotUpdateBuildStatus;
	using ERole = EHotUpdateStepRole;
	using EAction = EHotUpdateStepAction;
	using EFile = EHotUpdateIntermediate;

	using HotUpdatePipelineEvidence::FRoot;
	using HotUpdatePipelineEvidence::FStepTrace;

	struct FTool : IHotUpdateContainerTool
	{
		virtual FHotUpdateContainerToolResult Build(const FHotUpdateContainerToolInput&) override { return {}; }
	};

	static FHotUpdateStepResult Pass(const FHotUpdateBuildStep& Step)
	{
		return { EAction::Continue, {}, Step.Role == ERole::Commit };
	}

	struct FCompletionNotice
	{
		FGuid RunId;
		EStatus Status = EStatus::Failed;

		bool Matches(const FHotUpdateBuildOutcome& Result) const
		{
			return RunId.IsValid() && RunId == Result.RunId && Status == Result.Status;
		}

		FString Fields() const
		{
			return FString::Printf(TEXT(" notifiedRun=%s notifiedStatus=%d"), *RunId.ToString(), int32(Status));
		}
	};

	struct FProbe : FStepTrace
	{
		int32 Steps = 0;
		int32 Completed = 0;
		FCompletionNotice Notice;

		FHotUpdatePipelineCallbacks Hooks()
		{
			return {
				[this](const FHotUpdateBuildStep& Step, FHotUpdateBuildContext& Context, const FHotUpdateBuildCancellation&)
				{
					++Steps;
					Enter(Step, Context);
					return Pass(Step);
				}, {}, [this](const FHotUpdateBuildOutcome& Result)
				{
					++Completed;
					Notice = { Result.RunId, Result.Status };
				}
			};
		}

		FString CompletionSummary(const FHotUpdateBuildOutcome& Result) const
		{
			return Summary(Result, Completed) + Notice.Fields();
		}
	};

	static void CheckRetry(FAutomationTestBase& Test, const FHotUpdateBuildRequest& Input, const FString& Project,
		const FGuid& Previous, const FString& PreviousWork)
	{
		FProbe Retry;
		const auto Next = FHotUpdateBuildPipeline(Input, MakeShared<FTool>(), EMode::Build, Retry.Hooks(), Project).Run();
		Test.TestTrue(TEXT("同项目同输出重试，使用新目录且完成一次并释放"), Next.Status == EStatus::Succeeded
			&& Next.IsNormalExit() && Next.RunId != Previous && Retry.Completed == 1 && Retry.Work != PreviousWork
			&& Retry.Notice.Matches(Next) && Retry.Released() && Next.Diagnostics.IsEmpty());
		Test.AddInfo(FString::Printf(TEXT("Retry previous=%s %s"), *Previous.ToString(), *Retry.CompletionSummary(Next)));
	}

	static FHotUpdateBuildRequest Request(const FString& Output)
	{
		FHotUpdateBuildRequest Result;
		Result.OutputRoot = Output;
		return Result;
	}

	static void CheckPair(FAutomationTestBase& Test, const FString& Root, bool bBusy)
	{
		for (const bool bProject : { true, false })
		{
			const FString Project = Root / (bProject ? TEXT("B/../A/") : TEXT("B"));
			const FString Output = Root / (bProject ? TEXT("Separate") : TEXT("A/../Shared/"));
			const FName Lock = bProject ? TEXT("ProjectLock") : TEXT("OutputLock");
			FProbe Probe;
			FHotUpdateBuildPipeline Pipeline(Request(Output), MakeShared<FTool>(), EMode::Build, Probe.Hooks(), Project);
			const auto Result = Pipeline.Run();
			Pipeline.Advance();
			Test.TestTrue(TEXT("仅一次终态且通知与返回值一致"), Probe.Completed == 1 && Probe.Notice.Matches(Result));
			if (bBusy)
			{
				Test.TestTrue(*Lock.ToString(), Result.Status == EStatus::Blocked && Probe.Steps == 0
					&& Result.Diagnostics.Num() == 1 && Result.Diagnostics[0].Code == TEXT("Busy")
					&& Result.Diagnostics[0].Step == Lock && !Result.IsNormalExit());
			}
			else
			{
				Test.TestTrue(TEXT("释放后同一路径可重试"), Result.Status == EStatus::Succeeded
					&& Result.IsNormalExit() && Probe.Steps == 7 && !FPaths::DirectoryExists(Probe.Work));
			}
			Test.AddInfo(FString::Printf(TEXT("%s Run=%s status=%d steps=%d completions=%d"),
				*Lock.ToString(), *Result.RunId.ToString(), int32(Result.Status), Probe.Steps, Probe.Completed));
			Test.AddInfo(FString::Printf(TEXT("ProcessLock lock=%s %s"), *Lock.ToString(), *Probe.CompletionSummary(Result)));
		}
	}

	namespace fs = std::filesystem;
	static fs::path Native(const FString& Path)
	{
#if PLATFORM_WINDOWS
		return fs::path(*Path);
#else
		return fs::path(TCHAR_TO_UTF8(*Path));
#endif
	}

	static bool IsMarker(const FString& Root, const TCHAR* File)
	{
		FString Token;
		FGuid Id;
		return FFileHelper::LoadFileToString(Token, *(Root / File)) && Token.RemoveFromStart(TEXT("HU04:"))
			&& FGuid::ParseExact(Token, EGuidFormats::Digits, Id) && Id.IsValid();
	}

	static bool Mark(const FString& Root, const TCHAR* File)
	{
		std::error_code Error;
		fs::create_hard_link(Native(Root / TEXT("ready")), Native(Root / File), Error);
		return !Error;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdatePipelineProcessLock, "HotUpdate.Core.Pipeline.ProcessLock",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdatePipelineProcessLock::RunTest(const FString&)
{
	using namespace HotUpdateWorkspaceTests;
	FString Root, Role;
	const bool bRoot = FParse::Value(FCommandLine::Get(), TEXT("HU04LockRoot="), Root);
	const bool bRole = FParse::Value(FCommandLine::Get(), TEXT("HU04LockRole="), Role);
	const bool bLocal = !bRoot && !bRole;
	TUniquePtr<FRoot> Local;
	if (bLocal)
	{
		Local = MakeUnique<FRoot>();
		if (!TestTrue(TEXT("独立临时根"), Local->bOwned)) return false;
		Root = Local->Root;
	}
	else if (!bRoot || !bRole || FPaths::IsRelative(Root) ||
		(Role != TEXT("Holder") && Role != TEXT("Contender") && Role != TEXT("Retry")))
	{
		AddError(TEXT("指定新的绝对 HU04LockRoot 和 HU04LockRole=Holder/Contender/Retry。"));
		return false;
	}
	const FString A = Root / TEXT("A");
	const FString B = Root / TEXT("B");
	if (!bLocal && Role != TEXT("Holder"))
	{
		const bool bRetry = Role == TEXT("Retry");
		if (!TestTrue(TEXT("只使用持有方新建的测试根"), IsMarker(Root, bRetry ? TEXT("released") : TEXT("ready"))
			&& FPaths::DirectoryExists(A) && FPaths::DirectoryExists(B)
			&& (bRetry || !FPaths::FileExists(Root / TEXT("done"))))) return false;
		CheckPair(*this, Root, !bRetry);
		if (!bRetry) TestTrue(TEXT("通知持有方两种竞争均已结束"), Mark(Root, TEXT("done")));
		return true;
	}
	std::error_code Error;
	if (!TestTrue(TEXT("拒绝复用外部目录；父目录须已存在"),
		(bLocal || fs::create_directory(Native(Root), Error)) && fs::create_directory(Native(A), Error)
		&& fs::create_directory(Native(B), Error))) return false;

	auto Trace = MakeShared<FProbe>();
	auto Holder = MakeShared<FHotUpdateBuildPipeline>(Request(Root / TEXT("Shared")), MakeShared<FTool>(),
		EMode::Build, Trace->Hooks(), A);
	if (!TestTrue(TEXT("取得两把锁并进入本轮目录"), Holder->Advance() && Trace->Steps == 1
		&& FPaths::DirectoryExists(Trace->Work) && Trace->Work.EndsWith(Holder->GetRunId().ToString(EGuidFormats::Digits))))
		return false;
	const auto Release = [this, Holder, Trace]()
	{
		TestTrue(TEXT("持有者未被重置或取消"), Trace->Steps == 1 && Trace->Completed == 0
			&& !Holder->GetCancellation().IsCancellationRequested() && FPaths::DirectoryExists(Trace->Work));
		const auto Result = Holder->Run();
		TestTrue(TEXT("持有者完成一次并释放目录"), Result.Status == EStatus::Succeeded && Result.IsNormalExit()
			&& Trace->Completed == 1 && Trace->Notice.Matches(Result) && Trace->Steps == 7 && !FPaths::DirectoryExists(Trace->Work));
		AddInfo(FString::Printf(TEXT("Holder Run=%s status=%d completions=%d work=%s"),
			*Result.RunId.ToString(), int32(Result.Status), Trace->Completed, *Trace->Work));
		AddInfo(TEXT("ProcessLock owner ") + Trace->CompletionSummary(Result));
	};
	if (bLocal)
	{
		CheckPair(*this, Root, true);
		Release();
		CheckPair(*this, Root, false);
		return true;
	}
	const FString Token = TEXT("HU04:") + Holder->GetRunId().ToString(EGuidFormats::Digits);
	if (!TestTrue(TEXT("发布 ready"), FFileHelper::SaveStringToFile(Token, *(Root / TEXT("ready"))))) return false;
	AddCommand(new FUntilCommand([this, Root, Release]()
	{
		if (!FPaths::FileExists(Root / TEXT("done"))) return false;
		TestTrue(TEXT("收到本轮 done"), IsMarker(Root, TEXT("done")));
		Release();
		TestTrue(TEXT("发布 released"), Mark(Root, TEXT("released")));
		return true;
	}, [this, Release]()
	{
		AddError(TEXT("等待 Contender 的 done 超过 120 秒。"));
		Release();
		return true;
	}, 120.f));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdatePipelineBusy, "HotUpdate.Core.Pipeline.Busy",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdatePipelineBusy::RunTest(const FString&)
{
	using namespace HotUpdateWorkspaceTests;
	auto Temp = MakeShared<FRoot>();
	if (!TestTrue(TEXT("独立临时根"), Temp->bOwned)) return false;
	FProbe Preview;
	const auto ReadOnly = FHotUpdateBuildPipeline({}, MakeShared<FTool>(), EMode::Preview, Preview.Hooks(), Temp->Root).Run();
	TestTrue(TEXT("预览不创建目录"), Preview.Work.IsEmpty() && ReadOnly.Status == EStatus::Ready
		&& !FPaths::DirectoryExists(Temp->Root / TEXT("Saved")) && !FPaths::DirectoryExists(Temp->Root / TEXT("Intermediate")));
	FProbe Invalid;
	const auto Missing = FHotUpdateBuildPipeline({}, MakeShared<FTool>(), EMode::Build, Invalid.Hooks()).Run();
	TestTrue(TEXT("写任务不能隐式使用正式项目"), Missing.Status == EStatus::Failed && Invalid.Steps == 0
		&& Invalid.Completed == 1 && Missing.Diagnostics.Num() == 1 && Missing.Diagnostics[0].Code == TEXT("InvalidProjectRoot"));

	auto Service = MakeShared<FHotUpdateBuildService>();
	auto Panel = MakeShared<FHotUpdateBuildSubscription>();
	auto Results = MakeShared<TArray<FCompletionNotice>>();
	Panel->OnComplete = [Results](const FHotUpdateBuildOutcome& Result)
	{
		Results->Add({ Result.RunId, Result.Status });
	};
	const auto Active = MakeShared<FStepTrace>();
	const auto Rejected = MakeShared<FStepTrace>();
	const auto Execute = [](TSharedRef<FStepTrace> Trace)
	{
		return [Trace](const FHotUpdateBuildStep& Step, FHotUpdateBuildContext& Context, const FHotUpdateBuildCancellation&)
		{
			Trace->Enter(Step, Context);
			return Pass(Step);
		};
	};
	const auto First = Service->Start({}, MakeShared<FTool>(), EMode::Build, Execute(Active), Panel, Temp->Root);
	const auto Second = Service->Start({}, MakeShared<FTool>(), EMode::Build, Execute(Rejected), Panel, Temp->Root);
	TestTrue(TEXT("第二次提交立即被拒绝"), Second->Outcome.IsSet() && Second->Outcome->Status == EStatus::Blocked
		&& Second->Outcome->Diagnostics.Num() == 1 && Second->Outcome->Diagnostics[0].Code == TEXT("Busy")
		&& First->RunId != Second->RunId && !First->Outcome.IsSet() && !First->Cancellation.IsCancellationRequested());
	AddCommand(new FUntilCommand([this, Service, First, Second, Panel, Results, Temp, Active, Rejected]()
	{
		if (!Service->IsIdle()) return false;
		if (!TestTrue(TEXT("两轮均有终态，共收到两次通知"), First->Outcome.IsSet()
			&& Second->Outcome.IsSet() && Results->Num() == 2)) return true;
		const auto& Rejection = (*Results)[0];
		const auto& Owner = (*Results)[1];
		TestTrue(TEXT("原订阅不被拒绝的请求覆盖，两轮均只通知一次"),
			First->Outcome->Status == EStatus::Succeeded && First->Outcome->IsNormalExit()
			&& Active->Calls.Num() == 7 && Active->Released() && Rejected->Calls.IsEmpty()
			&& Rejection.RunId == Second->RunId && Rejection.Matches(Second->Outcome.GetValue())
			&& Owner.RunId == First->RunId && Owner.Matches(First->Outcome.GetValue()));
		AddInfo(TEXT("Busy rejected ") + Rejected->Summary(Second->Outcome.GetValue(),
			int32(Algo::CountBy(*Results, Second->RunId, &FCompletionNotice::RunId))) + Rejection.Fields());
		AddInfo(TEXT("Busy owner ") + Active->Summary(First->Outcome.GetValue(),
			int32(Algo::CountBy(*Results, First->RunId, &FCompletionNotice::RunId))) + Owner.Fields());
		CheckRetry(*this, {}, Temp->Root, First->RunId, Active->Work);
		return true;
	}, [this]() { AddError(TEXT("Busy 等待超时")); return true; }, 15.f));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdatePipelineWorkspaceOwnership, "HotUpdate.Core.Pipeline.WorkspaceOwnership",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdatePipelineWorkspaceOwnership::RunTest(const FString&)
{
	using namespace HotUpdateWorkspaceTests;
	FRoot Temp;
	if (!TestTrue(TEXT("独立临时根"), Temp.bOwned)) return false;
	std::error_code Error;
	const FString A = Temp.Root / TEXT("A");
	const FString B = Temp.Root / TEXT("B");
	if (!TestTrue(TEXT("独占创建两个项目"), fs::create_directory(Native(A), Error)
		&& fs::create_directory(Native(B), Error))) return false;

	// 同一把锁在本轮只取一次，但其他请求无论以项目还是输出名义申请都应被拒绝。
	{
		const auto Same = Request(B / TEXT("../A/"));
		FProbe Owner;
		FHotUpdateBuildPipeline Holder(Same, MakeShared<FTool>(), EMode::Build, Owner.Hooks(), A);
		if (TestTrue(TEXT("项目与输出规范路径相同，不与自己冲突"), Holder.Advance() && Owner.bOwnedWork))
		{
			for (const bool bProject : { true, false })
			{
				FProbe Other;
				const auto Input = Request(bProject ? Temp.Root / TEXT("Separate") : A);
				const auto Busy = FHotUpdateBuildPipeline(Input, MakeShared<FTool>(), EMode::Build,
					Other.Hooks(), bProject ? A : B).Run();
				const FName Lock = bProject ? TEXT("ProjectLock") : TEXT("OutputLock");
				TestTrue(*Lock.ToString(), Busy.Status == EStatus::Blocked && Other.Steps == 0 && Other.Completed == 1
					&& Other.Notice.Matches(Busy) && Busy.Diagnostics.Num() == 1 && Busy.Diagnostics[0].Code == TEXT("Busy")
					&& Busy.Diagnostics[0].Step == Lock
					&& Owner.Steps == 1 && Owner.Completed == 0 && !Holder.GetCancellation().IsCancellationRequested());
			}
			const auto Done = Holder.Run();
			TestTrue(TEXT("原请求独立完成并释放"), Done.Status == EStatus::Succeeded && Done.IsNormalExit()
				&& Owner.Completed == 1 && Owner.Notice.Matches(Done) && Owner.Released());
			AddInfo(TEXT("WorkspaceOwnership sameKey ") + Owner.CompletionSummary(Done));
			CheckRetry(*this, Same, A, Done.RunId, Owner.Work);
		}
	}

	// 独立于上面的同键场景。首步后换掉目录实体，原路径下的文件连同标记都与原件相同。
	FProbe Trace;
	auto Hooks = Trace.Hooks();
	Hooks.Execute = [&](const FHotUpdateBuildStep& Step, FHotUpdateBuildContext& Context, const FHotUpdateBuildCancellation&)
	{
		Trace.Enter(Step, Context);
		if (Step.Role != ERole::Analysis) return Pass(Step);
		FHotUpdateStepResult Failure;
		TestTrue(TEXT("拒绝经替换目录暂存共享配置并报告原因"),
			!Context.WriteIntermediate(EFile::BasePackage, TEXT("{}"), Failure.Diagnostics) && !Failure.Diagnostics.IsEmpty());
		return Failure;
	};
	const auto Input = Request(Temp.Root / TEXT("Output"));
	FHotUpdateBuildPipeline Run(Input, MakeShared<FTool>(), EMode::Build, MoveTemp(Hooks), Temp.Root);
	const FString Id = Run.GetRunId().ToString(EGuidFormats::Digits);
	const FString Moved = Temp.Root / (TEXT("Moved-") + Id);
	FString Marker;
	if (!TestTrue(TEXT("只移动本轮临时根内已核对 RunId 的工作目录"), Run.Advance() && Trace.bOwnedWork
		&& FPaths::IsUnderDirectory(Trace.Work, Temp.Root) && FPaths::IsUnderDirectory(Moved, Temp.Root)
		&& fs::is_directory(fs::symlink_status(Native(Trace.Work), Error))
		&& fs::symlink_status(Native(Moved), Error).type() == fs::file_type::not_found
		&& FFileHelper::LoadFileToString(Marker, *(Trace.Work / TEXT(".owner"))) && Marker == Id)) return false;
	fs::rename(Native(Trace.Work), Native(Moved), Error);
	if (!TestTrue(TEXT("移走原目录"), !Error)) return false;
	Temp.Written.Add(Moved / TEXT(".owner"));
	const FString Payload = TEXT("fixture-") + Id;
	if (!TestTrue(TEXT("独占创建替换目录和本测夹具"), fs::create_directory(Native(Trace.Work), Error)
		&& Temp.Save(Moved / TEXT("fixture.txt"), Payload))) return false;
	for (const TCHAR* Name : { TEXT(".owner"), TEXT("fixture.txt") })
	{
		const FString Copy = Trace.Work / Name;
		if (!TestTrue(TEXT("仅复制到尚不存在的夹具路径"),
			fs::copy_file(Native(Moved / Name), Native(Copy), Error))) return false;
		Temp.Written.Add(Copy);
	}

	const auto Result = Run.Run();
	TestTrue(TEXT("目录归属变化有清理诊断且只完成一次"), Result.Status == EStatus::Failed && Trace.Completed == 1
		&& Trace.Notice.Matches(Result) && Result.Diagnostics.ContainsByPredicate([&](const FHotUpdateDiagnostic& Item)
		{
			return Item.Code == TEXT("WorkspaceCleanupFailed") && Item.ResourceKey == Trace.Work;
		}));
	CheckRetry(*this, Input, Temp.Root, Result.RunId, Trace.Work);
	bool bBothRetained = true;
	for (const FString& Dir : { Moved, Trace.Work })
	{
		FString Text;
		const bool bIntact = FFileHelper::LoadFileToString(Text, *(Dir / TEXT(".owner"))) && Text == Id
			&& FFileHelper::LoadFileToString(Text, *(Dir / TEXT("fixture.txt"))) && Text == Payload;
		TestTrue(TEXT("收尾和重试均保留原目录与替换目录中的标记和夹具"), bIntact);
		bBothRetained &= bIntact;
	}
	// 原路径已指向别的目录，按路径判定删除不适用（released=na）。留存看两份实物，写权看上面的 Retry。
	const FStepTrace StepsOnly{ Trace.Calls, Trace.Threads, {}, false };
	AddInfo(FString::Printf(TEXT("WorkspaceOwnership replaced %s%s bothRetained=%d"),
		*StepsOnly.Summary(Result, Trace.Completed), *Trace.Notice.Fields(), int32(bBothRetained)));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdatePipelineCommitRace, "HotUpdate.Core.Pipeline.CommitRace",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdatePipelineCommitRace::RunTest(const FString&)
{
	using namespace HotUpdateWorkspaceTests;
	FRoot Temp;
	if (!TestTrue(TEXT("独立临时根"), Temp.bOwned)) return false;
	for (const EStatus Expected : { EStatus::Cancelled, EStatus::Failed, EStatus::Succeeded })
	{
		FProbe Trace;
		int32 Commits = 0;
		auto Hooks = Trace.Hooks();
		Hooks.OnProgress = [this](FHotUpdateBuildProgress Event)
		{
			TestEqual(TEXT("进入提交即禁用取消"), Event.bCanCancel, Event.StepId != TEXT("CommitAndRegister"));
		};
		Hooks.Execute = [&](const FHotUpdateBuildStep& Step, FHotUpdateBuildContext& Context,
			const FHotUpdateBuildCancellation& Cancel)
		{
			Trace.Enter(Step, Context);
			if (Step.Role == ERole::Commit)
			{
				++Commits;
				TestFalse(TEXT("提交中不能再接受取消"), Cancel.RequestCancel());
				if (Expected == EStatus::Failed)
				{
					FHotUpdateStepResult Failure;
					Failure.Diagnostics.Add({ TEXT("InjectedCommitFailure"), EHotUpdateDiagnosticSeverity::Error, {}, {}, {}, {} });
					return Failure;
				}
			}
			return Pass(Step);
		};
		FHotUpdateBuildPipeline Pipeline({}, MakeShared<FTool>(), EMode::Build, MoveTemp(Hooks), Temp.Root);
		while (Pipeline.NextStep() && Pipeline.NextStep()->Role != ERole::Commit) Pipeline.Advance();
		if (Expected == EStatus::Cancelled) TestTrue(TEXT("最后提交门前仍可取消"), Pipeline.GetCancellation().RequestCancel());
		const auto Result = Pipeline.Run();
		Pipeline.Run();
		TestTrue(TEXT("按实际提交或失败结果结束"), Result.Status == Expected && Trace.Completed == 1
			&& Trace.Notice.Matches(Result) && Commits == int32(Expected != EStatus::Cancelled) && Trace.Released()
			&& Trace.Calls.Num() == 6 + Commits && Result.Diagnostics.Num() == int32(Expected == EStatus::Failed)
			&& (Expected != EStatus::Failed || (Result.Diagnostics[0].Code == TEXT("InjectedCommitFailure")
				&& Result.Diagnostics[0].Step == TEXT("CommitAndRegister")))
			&& !Pipeline.GetCancellation().RequestCancel());
		AddInfo(FString::Printf(TEXT("CommitRace commits=%d %s"), Commits, *Trace.CompletionSummary(Result)));
		CheckRetry(*this, {}, Temp.Root, Result.RunId, Trace.Work);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdatePipelineIntermediateScope, "HotUpdate.Core.Pipeline.IntermediateScope",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdatePipelineIntermediateScope::RunTest(const FString&)
{
	using namespace HotUpdateWorkspaceTests;
	FRoot Temp;
	if (!TestTrue(TEXT("独立临时根"), Temp.bOwned)) return false;
	const FString Minimal = Temp.Root / TEXT("Intermediate/MinimalPackageConfig.json");
	const FString Identity = Temp.Root / TEXT("Intermediate/HotUpdateBasePackage.json");
	const FString Foreign = TEXT("{\"owner\":\"other\"}");
	for (const auto& Path : { Minimal, Identity })
	{
		if (!TestTrue(TEXT("准备已知残留夹具"), Temp.Save(Path, Foreign))) return false;
		FProbe Probe;
		const auto Result = FHotUpdateBuildPipeline({}, MakeShared<FTool>(), EMode::Build, Probe.Hooks(), Temp.Root).Run();
		FString Text;
		TestTrue(TEXT("拒绝来源不明的共享文件且原样保留"), Result.Status == EStatus::Failed && Probe.Completed == 1
			&& Probe.Steps == 0 && Result.Diagnostics.Num() == 1 && Result.Diagnostics[0].Code == TEXT("IntermediateConflict")
			&& Result.Diagnostics[0].ResourceKey == Path && FFileHelper::LoadFileToString(Text, *Path) && Text == Foreign);
		if (!TestTrue(TEXT("移除本测残留夹具"), IFileManager::Get().Delete(*Path))) return false;
	}
	for (const bool bReplace : { false, true })
	{
		FProbe Trace;
		auto Hooks = Trace.Hooks();
		Hooks.Execute = [&](const FHotUpdateBuildStep&, FHotUpdateBuildContext& Context, const FHotUpdateBuildCancellation&)
		{
			Trace.Work = Context.ResolvedPaths.WorkingDirectory;
			FHotUpdateStepResult Result;
			if (!Context.WriteIntermediate(EFile::MinimalPackageConfig, TEXT("{}"), Result.Diagnostics)
				|| !Context.WriteIntermediate(EFile::BasePackage, TEXT("{}"), Result.Diagnostics)) return Result;
			if (bReplace)
			{
				TestTrue(TEXT("模拟外部替换同内容文件、原地改写另一份文件"),
					IFileManager::Get().Delete(*Identity) && Temp.Save(Identity, TEXT("{}")) && Temp.Save(Minimal, Foreign));
			}
			Result.Diagnostics.Add({ TEXT("ToolFailed"), EHotUpdateDiagnosticSeverity::Error, {}, {}, {}, {} });
			return Result;
		};
		const auto Result = FHotUpdateBuildPipeline({}, MakeShared<FTool>(), EMode::Build, MoveTemp(Hooks), Temp.Root).Run();
		TestTrue(TEXT("首个业务错误不丢失，清理继续到工作目录"), Result.Status == EStatus::Failed && Trace.Completed == 1
			&& !Result.Diagnostics.IsEmpty() && Result.Diagnostics[0].Code == TEXT("ToolFailed")
			&& !FPaths::DirectoryExists(Trace.Work));
		if (bReplace)
		{
			FString Text;
			TestTrue(TEXT("逆序追加清理失败，保留非本轮内容"), Result.Diagnostics.Num() == 3
				&& Result.Diagnostics[1].Code == TEXT("IntermediateCleanupFailed") && Result.Diagnostics[1].ResourceKey == Identity
				&& Result.Diagnostics[2].Code == TEXT("IntermediateCleanupFailed") && Result.Diagnostics[2].ResourceKey == Minimal
				&& FPaths::FileExists(Identity) && FFileHelper::LoadFileToString(Text, *Minimal) && Text == Foreign);
			if (!TestTrue(TEXT("仅移除本测替换夹具"), IFileManager::Get().Delete(*Identity)
				&& IFileManager::Get().Delete(*Minimal))) return false;
		}
		else TestTrue(TEXT("两份共享配置都释放"), Result.Diagnostics.Num() == 1
			&& !FPaths::FileExists(Minimal) && !FPaths::FileExists(Identity));
	}
	FProbe Retry;
	TestTrue(TEXT("清理失败也释放写权"), FHotUpdateBuildPipeline({}, MakeShared<FTool>(), EMode::Build,
		Retry.Hooks(), Temp.Root).Run().IsNormalExit());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdatePipelineCancelDuringWork, "HotUpdate.Core.Pipeline.CancelDuringWork",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdatePipelineCancelDuringWork::RunTest(const FString&)
{
	using namespace HotUpdateWorkspaceTests;
	struct FDelayedTool final : IHotUpdateContainerTool, FStepTrace
	{
		TOptional<FHotUpdateBuildCancellation> Cancel;
		std::atomic<bool> Entered{false};
		std::atomic<bool> SawCancel{false};
		std::atomic<bool> AllowExit{false};
		std::atomic<bool> Exited{false};
		int32 LaterSteps = 0;
		int32 Completions = 0;
		FCompletionNotice Notice;
		bool bLastWrite = false;
		bool bCompletedAfterExit = false;

		virtual FHotUpdateContainerToolResult Build(const FHotUpdateContainerToolInput& Input) override
		{
			const double Deadline = FPlatformTime::Seconds() + 12.0;
			Entered.store(true);
			while (!AllowExit.load() && FPlatformTime::Seconds() < Deadline)
			{
				if (Cancel->IsCancellationRequested()) SawCancel.store(true);
				FPlatformProcess::SleepNoStats(0.001f);
			}
			// 不能安全终止的工具在收到取消后还会写入，并最终报告成功。
			bLastWrite = FPaths::DirectoryExists(Work) && FFileHelper::SaveStringToFile(TEXT("late"), *Input.OutputPath);
			FHotUpdateContainerToolResult Result;
			Result.bSuccess = bLastWrite;
			Exited.store(true);
			return Result;
		}
	};
	auto Temp = MakeShared<FRoot>();
	if (!TestTrue(TEXT("独立临时根"), Temp->bOwned)) return false;
	auto Service = MakeShared<FHotUpdateBuildService>();
	auto Panel = MakeShared<FHotUpdateBuildSubscription>();
	auto Tool = MakeShared<FDelayedTool>();
	Panel->OnComplete = [Tool](const FHotUpdateBuildOutcome& Result)
	{
		++Tool->Completions;
		Tool->Notice = { Result.RunId, Result.Status };
		Tool->bCompletedAfterExit = Tool->Exited.load() && !FPaths::DirectoryExists(Tool->Work);
	};
	FHotUpdateBuildRequest Input;
	Input.Kind = EHotUpdateBuildKind::Patch;
	const auto Handle = Service->Start(Input, Tool, EMode::Build,
		[Tool](const FHotUpdateBuildStep& Step, FHotUpdateBuildContext& Context, const FHotUpdateBuildCancellation& Cancel)
		{
			Tool->Enter(Step, Context);
			if (Step.StepId == TEXT("Cook"))
			{
				Tool->Cancel.Emplace(Cancel);
				FHotUpdateContainerToolInput ToolInput;
				ToolInput.OutputPath = Tool->Work / TEXT("late.tmp");
				Context.ToolResult = Context.ContainerTool->Build(ToolInput);
			}
			else if (Tool->Exited.load()) ++Tool->LaterSteps;
			return Pass(Step);
		}, Panel, Temp->Root);
	AddCommand(new FUntilCommand([this, Service, Panel, Handle, Tool, Temp, Input]()
	{
		if (!Service->IsIdle())
		{
			if (Tool->Entered.load() && !Handle->Cancellation.IsCancellationRequested())
			{
				TestTrue(TEXT("工具执行中接受取消"), Handle->Cancellation.RequestCancel());
			}
			if (Tool->SawCancel.load() && !Tool->AllowExit.load())
			{
				TestTrue(TEXT("工具收到取消但尚未退出：不清目录、不通知"), !Tool->Exited.load()
					&& FPaths::DirectoryExists(Tool->Work) && !Handle->Outcome.IsSet() && !Tool->Completions);
				FProbe Other;
				const auto Busy = FHotUpdateBuildPipeline({}, MakeShared<FTool>(), EMode::Build, Other.Hooks(), Temp->Root).Run();
				TestTrue(TEXT("等待工具退出时继续持有锁"), Busy.Status == EStatus::Blocked && Other.Steps == 0);
				Tool->AllowExit.store(true);
			}
			return false;
		}
		TestTrue(TEXT("工具晚到成功不能覆盖取消，清理后才通知一次"), Tool->SawCancel.load() && Tool->AllowExit.load()
			&& Tool->bLastWrite && Tool->bCompletedAfterExit && Tool->Completions == 1 && Tool->LaterSteps == 0
			&& Handle->Outcome.IsSet() && Handle->Outcome->Status == EStatus::Cancelled
			&& Tool->Notice.RunId == Handle->RunId && Tool->Notice.Matches(Handle->Outcome.GetValue())
			&& Handle->Outcome->Diagnostics.IsEmpty() && !Handle->Cancellation.RequestCancel());
		TestTrue(TEXT("未进入注册，工具退出后清理"), !Tool->Calls.Contains(FName(TEXT("CommitAndRegister"))) && Tool->Released());
		AddInfo(FString::Printf(TEXT("Run=%s sawCancel=%d lateWrite=%d afterExit=%d laterSteps=%d completions=%d"),
			*Handle->RunId.ToString(), int32(Tool->SawCancel.load()), int32(Tool->bLastWrite),
			int32(Tool->bCompletedAfterExit), Tool->LaterSteps, Tool->Completions));
		if (Handle->Outcome.IsSet()) AddInfo(TEXT("CancelDuringWork ")
			+ Tool->Summary(Handle->Outcome.GetValue(), Tool->Completions) + Tool->Notice.Fields());
		CheckRetry(*this, Input, Temp->Root, Handle->RunId, Tool->Work);
		return true;
	}, [this, Tool]()
	{
		Tool->AllowExit.store(true);
		AddError(TEXT("延迟工具取消测试超时。"));
		return true;
	}, 18.f));
	return true;
}

#endif
