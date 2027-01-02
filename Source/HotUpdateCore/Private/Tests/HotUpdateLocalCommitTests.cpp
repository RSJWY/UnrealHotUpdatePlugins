// Copyright czm. All Rights Reserved.

#include "Build/HotUpdateLocalCommit.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Tests/HotUpdateLocalCommitFixture.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateLocalCommitRecovery, "HotUpdate.Core.LocalCommit.RecoveryMatrix",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateLocalCommitRecovery::RunTest(const FString&)
{
	using namespace HotUpdateCommitTests;
	const struct
	{
		const TCHAR* Name;
		EPoint Point;
		int32 Index;
		EFault Fault;
		int32 Before; // 已改名的目录数；-1 表示尚未写入文件。
		bool bRegistered;
		const TCHAR* Recovery;
	} Cases[] = {
		{ TEXT("BeforeWriting"), EPoint::StagingReady, -1, EFault::Interrupt, -1, false, TEXT("") },
		{ TEXT("AfterVerification"), EPoint::Prepared, -1, EFault::Interrupt, 0, false, TEXT("") },
		{ TEXT("BeforeFirstRename"), EPoint::BeforeRename, 0, EFault::Interrupt, 0, false, TEXT("CommitIsolated") },
		{ TEXT("FirstRename"), EPoint::AfterRename, 0, EFault::Interrupt, 1, false, TEXT("CommitIsolated") },
		{ TEXT("SecondRenameFailed"), EPoint::BeforeRename, 1, EFault::Fail, 0, false, TEXT("") },
		{ TEXT("BothRenamed"), EPoint::AfterRename, 1, EFault::Interrupt, 2, false, TEXT("CommitIsolated") },
		{ TEXT("BeforeReplace"), EPoint::BeforeReplace, -1, EFault::Interrupt, 2, false, TEXT("CommitIsolated") },
		{ TEXT("ReplaceFailed"), EPoint::BeforeReplace, -1, EFault::Fail, 0, false, TEXT("") },
		{ TEXT("RollbackFailed"), EPoint::BeforeRollback, 1, EFault::Fail, 2, false, TEXT("CommitIsolated") },
		{ TEXT("PartialRollback"), EPoint::AfterRollback, 1, EFault::Interrupt, 1, false, TEXT("CommitIsolated") },
		{ TEXT("RollbackUnmarked"), EPoint::AfterRollback, 0, EFault::Interrupt, 0, false, TEXT("CommitIsolated") },
		{ TEXT("LostReply"), EPoint::AfterReplace, -1, EFault::Fail, 2, true, TEXT("CommitRecovered") },
		{ TEXT("AfterReplace"), EPoint::AfterReplace, -1, EFault::Interrupt, 2, true, TEXT("CommitRecovered") },
		{ TEXT("BeforeFinish"), EPoint::BeforeFinish, -1, EFault::Interrupt, 2, true, TEXT("CommitRecovered") },
	};
	for (const auto& Case : Cases)
	{
		FSandbox Temp;
		if (!TestTrue(TEXT("独立测试项目"), Temp.bOwned)) return false;
		FRun Old(Temp), Other(Temp), Attempt(Temp);
		Old.Input.TargetVersion = TEXT("1.0.0");
		Other.Input.Platform = EPlatform::Linux;
		FSnapshot Original, AtBreak, Recovered, Last;
		if (!TestTrue(Case.Name, Old.Run().Status == EStatus::Succeeded && Other.Run().Status == EStatus::Succeeded
			&& Temp.Read(Original) && Original.Records.Num() == 2 && Old.Intact(true, true) && Other.Intact(true, true))) return false;
		int32 Hits = 0;
		Attempt.Fault = [&](EPoint Point, int32 Index, const auto&)
		{
			if (Point == Case.Point && Index == Case.Index)
			{
				++Hits;
				return Case.Fault;
			}
			if ((Case.Point == EPoint::BeforeRollback || Case.Point == EPoint::AfterRollback) && Point == EPoint::BeforeReplace)
				return EFault::Fail;
			return EFault::None;
		};
		const auto Failed = Attempt.Run();
		if (!TestTrue(Case.Name, Hits == 1 && Attempt.Completions == 1 && Failed.Status == EStatus::Failed
			&& !Failed.IsNormalExit() && Failed.Artifacts.OutputDirectory.IsEmpty() && Has(Failed, TEXT("InjectedCommitFault"))
			&& Temp.Read(AtBreak) && (AtBreak.Digest != Original.Digest) == Case.bRegistered
			&& AtBreak.Contains(Attempt.Input.TargetVersion, EPlatform::Windows) == Case.bRegistered
			&& (Case.Before < 0 ? Attempt.Staged.IsEmpty() : Attempt.Intact(Case.Before >= 1, Case.Before == 2))
			&& Old.Intact(true, true) && Other.Intact(true, true))) return false;
		if (Case.Point == EPoint::BeforeReplace && Case.Fault == EFault::Fail)
			TestTrue(TEXT("替换返回失败，内存恢复原表"), Attempt.ReadBack.Digest == Original.Digest);
		if (Case.Point == EPoint::AfterReplace && Case.Fault == EFault::Fail)
			TestTrue(TEXT("替换成功但返回异常，实际表与完整产物均吻合才保留"), Attempt.ReadBack.Digest == AtBreak.Digest);
		if (!Twice(*this, Temp, true, FName(Case.Recovery))) return false;
		if (!TestTrue(Case.Name, Temp.Read(Recovered) && AtBreak.Digest == Recovered.Digest
			&& Recovered.Contains(TEXT("1.0.0"), EPlatform::Windows) && Recovered.Contains(TEXT("2.0.0"), EPlatform::Linux)
			&& Old.Intact(true, true) && Other.Intact(true, true)
			&& (Case.Before < 0 || Attempt.Intact(Case.bRegistered, Case.bRegistered)))) return false;

		FRun Retry(Temp);
		const auto Retried = Retry.Run();
		if (Case.bRegistered)
		{
			TestTrue(TEXT("已提交的版本不能补写或重新覆盖"), Retried.Status == EStatus::Failed && Has(Retried, TEXT("TargetExists"))
				&& Retry.Commits == 0 && Attempt.Intact(true, true) && Temp.Read(Last) && Last.Digest == Recovered.Digest);
			FRun Next(Temp);
			Next.Input.TargetVersion = TEXT("2.0.1");
			TestTrue(TEXT("使用新版本继续构建"), Next.Run().Status == EStatus::Succeeded && Next.Intact(true, true));
		}
		else
		{
			TestTrue(TEXT("未提交目标重试使用不同 RunId 和新空目录"), Retried.Status == EStatus::Succeeded
				&& Retried.RunId != Failed.RunId && Retry.bEmpty && Retry.Intact(true, true)
				&& (Case.Before < 0 || Retry.Paths.StagedOutput != Attempt.Paths.StagedOutput));
		}
		TestTrue(TEXT("最终仍保留旧容器、其他平台及目标"), Temp.Read(Last) && Last.Records.Num() == (Case.bRegistered ? 4 : 3)
			&& Last.Contains(TEXT("2.0.0"), EPlatform::Windows) && Last.Contains(TEXT("2.0.0"), EPlatform::Linux)
			&& Last.Contains(TEXT("1.0.0"), EPlatform::Windows) && Old.Intact(true, true) && Other.Intact(true, true));
		AddInfo(FString::Printf(TEXT("K5 case=%s run=%s finals=%d original=%s recovered=%s retry=%s registered=%d"),
			Case.Name, *Failed.RunId.ToString(), Case.Before, *Original.Digest, *Recovered.Digest,
			*Retried.RunId.ToString(), int32(Case.bRegistered)));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateLocalCommitKinds, "HotUpdate.Core.LocalCommit.PathsAndRegistry",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateLocalCommitKinds::RunTest(const FString&)
{
	using namespace HotUpdateCommitTests;
	FSandbox Temp;
	if (!TestTrue(TEXT("隔离项目"), Temp.bOwned)) return false;
	FRun Base(Temp), Patch(Temp, EKind::Patch), Custom(Temp, EKind::Custom);
	Base.Input.TargetVersion = TEXT("1.0.0");
	const auto First = Base.Run();
	if (!TestTrue(TEXT("首包归档和独立基线，UAT 可直接使用暂存父目录"), First.Status == EStatus::Succeeded
		&& Base.bEmpty && Base.Intact(true, true) && Base.Paths.FinalOutput == Base.Input.OutputRoot / TEXT("1.0.0/Windows")
		&& Base.Paths.FinalVersion == Temp.Paths.GetVersionsRootDir() / TEXT("1.0.0/Windows")
		&& Base.Paths.StagedOutput.EndsWith(TEXT("/Windows")) && !FPaths::DirectoryExists(FPaths::GetPath(Base.Paths.StagedOutput))
		&& First.Artifacts.FileManifestPath == Base.Paths.FinalVersion / TEXT("filemanifest.json")
		&& First.Artifacts.ExecutablePath == Base.Paths.FinalOutput / TEXT("Game.exe"))) return false;
	Patch.Input.OutputRoot = Temp.Root / TEXT("Patch 自选");
	const auto Next = Patch.Run();
	const auto* Record = Patch.ReadBack.Records.FindByPredicate([](const auto& Row) { return Row.Kind == EKind::Patch; });
	TestTrue(TEXT("补丁候选只记最终路径，按直接基准注册"), Next.Status == EStatus::Succeeded && Patch.Intact(true, true)
		&& Patch.Paths.FinalOutput == Patch.Paths.FinalVersion && Patch.Paths.StagedOutput == Patch.Paths.StagedVersion
		&& Record && Record->BaseVersion == Patch.Input.ParentVersion && Record->VersionString == Patch.Input.TargetVersion
		&& Record->FileManifestPath == Patch.Paths.FinalVersion / TEXT("filemanifest.json")
		&& Record->UtocPath == Patch.Paths.FinalVersion / TEXT("Paks/Test_P.pak") && Record->AssetCount == 2 && Record->PackageSize == 7);
	const FString RegistryId = HotUpdateLocal::Identity(Temp.Registry, false);
	const auto Package = Custom.Run();
	FSnapshot Actual;
	TestTrue(TEXT("自定义包与补丁同名但不引用或触碰版本表"), Package.Status == EStatus::Succeeded && Custom.Intact(true, false)
		&& Custom.Paths.FinalVersion.IsEmpty() && Custom.Paths.FinalOutput == Temp.Paths.GetCustomPackagesRootDir() / TEXT("2.0.0/Windows")
		&& Custom.ReadBack.Digest.IsEmpty() && Temp.Read(Actual) && Actual.Digest == Patch.ReadBack.Digest
		&& RegistryId == HotUpdateLocal::Identity(Temp.Registry, false));
	FRun Collision(Temp, EKind::Custom);
	TestTrue(TEXT("自定义同名不能覆盖"), Has(Collision.Run(), TEXT("TargetExists")) && Collision.Staged.IsEmpty()
		&& Custom.Intact(true, false) && Patch.Intact(true, true) && Base.Intact(true, true));
	for (const bool bRenamed : { false, true })
	{
		FSandbox Solo;
		if (!TestTrue(TEXT("自定义包独立项目"), Solo.bOwned)) return false;
		FRun Interrupted(Solo, EKind::Custom);
		Interrupted.Fault = [bRenamed](EPoint Point, int32, const auto&)
		{
			return Point == (bRenamed ? EPoint::AfterRename : EPoint::BeforeRename) ? EFault::Interrupt : EFault::None;
		};
		TestTrue(TEXT("自定义包按唯一目录判断提交，空项目不创建注册表"), Interrupted.Run().Status == EStatus::Failed
			&& Twice(*this, Solo, true, bRenamed ? FName(TEXT("CommitRecovered")) : FName(TEXT("CommitIsolated")))
			&& Interrupted.Intact(bRenamed, false) && !FPaths::FileExists(Solo.Registry));
		FRun Retry(Solo, EKind::Custom);
		const auto Retried = Retry.Run();
		TestTrue(TEXT("自定义包重试与磁盘一致"), (bRenamed ? Has(Retried, TEXT("TargetExists")) : Retried.Status == EStatus::Succeeded)
			&& !FPaths::FileExists(Solo.Registry));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateLocalCommitCancellation, "HotUpdate.Core.LocalCommit.Cancellation",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateLocalCommitCancellation::RunTest(const FString&)
{
	using namespace HotUpdateCommitTests;
	for (const auto Gate : { EPoint::Prepared, EPoint::BeforeRename, EPoint::AfterRename, EPoint::BeforeReplace,
		EPoint::AfterReplace, EPoint::BeforeFinish })
	{
		FSandbox Temp;
		if (!TestTrue(TEXT("独立项目"), Temp.bOwned)) return false;
		FRun Attempt(Temp);
		bool bAccepted = false;
		int32 Hits = 0;
		Attempt.Fault = [&](EPoint Point, int32 Index, const FHotUpdateBuildCancellation& Cancellation)
		{
			if (Point == Gate && Index <= 0)
			{
				++Hits;
				bAccepted = Cancellation.RequestCancel();
			}
			return EFault::None;
		};
		const auto Done = Attempt.Run();
		const bool bBefore = Gate == EPoint::Prepared;
		TestTrue(TEXT("取消和提交仅有一方获胜，不报告虚假终态"), Hits == 1 && bAccepted == bBefore
			&& Attempt.Completions == 1 && Attempt.Commits == (bBefore ? 0 : 1)
			&& Done.Status == (bBefore ? EStatus::Cancelled : EStatus::Succeeded)
			&& FPaths::FileExists(Temp.Registry) != bBefore && Attempt.Intact(!bBefore, !bBefore));
		if (!Twice(*this, Temp, true)) return false;
		FRun Retry(Temp);
		const auto Again = Retry.Run();
		TestTrue(TEXT("取消后可重试，晚到取消不能重新提交"), bBefore ? Again.Status == EStatus::Succeeded
			: Has(Again, TEXT("TargetExists")) && Attempt.Intact(true, true));
	}
	FSandbox Temp;
	if (!TestTrue(TEXT("隔离失败竞争"), Temp.bOwned)) return false;
	FRun Failure(Temp);
	bool bLate = false;
	Failure.Fault = [&](EPoint Point, int32, const FHotUpdateBuildCancellation& Cancellation)
	{
		if (Point != EPoint::BeforeReplace) return EFault::None;
		bLate = !Cancellation.RequestCancel();
		return EFault::Fail;
	};
	const auto Result = Failure.Run();
	TestTrue(TEXT("晚到取消不能把提交失败改为取消或成功"), bLate && Result.Status == EStatus::Failed && Failure.Completions == 1
		&& Failure.Intact(false, false) && !FPaths::FileExists(Temp.Registry));
	return true;
}

#endif
