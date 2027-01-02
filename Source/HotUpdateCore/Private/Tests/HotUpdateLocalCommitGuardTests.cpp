// Copyright czm. All Rights Reserved.

#include "Build/HotUpdateLocalCommit.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Tests/HotUpdateLocalCommitFixture.h"

#if PLATFORM_WINDOWS
#include "Windows/WindowsHWrapper.h"
#endif

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateLocalCommitGuards, "HotUpdate.Core.LocalCommit.PreflightAndWriteAccess",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateLocalCommitGuards::RunTest(const FString&)
{
	using namespace HotUpdateCommitTests;
	FSandbox Temp;
	if (!TestTrue(TEXT("隔离项目"), Temp.bOwned)) return false;
	for (auto Mode : { EHotUpdateRunMode::Preview, EHotUpdateRunMode::InMemoryTest })
	{
		FRun ReadOnly(Temp);
		const auto Result = ReadOnly.Run(Mode);
		TestTrue(TEXT("预览和内存替身均无权恢复或创建暂存"), Result.Status == EStatus::Failed
			&& Has(Result, TEXT("NoWriteAccess")) && ReadOnly.Completions == 1 && !FPaths::DirectoryExists(Temp.Root / TEXT("Saved")));
	}
	FRun BadVersion(Temp), BadPlatform(Temp), Full(Temp), NoWrite(Temp);
	BadVersion.Input.TargetVersion = TEXT("../1.0.0");
	BadPlatform.Input.Platform = EPlatform(255);
	TestTrue(TEXT("非法版本或平台不能推导目录"), Has(BadVersion.Run(), TEXT("InvalidCommitTarget"))
		&& Has(BadPlatform.Run(), TEXT("InvalidCommitTarget")) && !FPaths::FileExists(Temp.Registry));
	Full.Space.BaseVersionBytes = MAX_uint64;
	TestTrue(TEXT("另一根空间不足，未启动生成器"), Has(Full.Run(), TEXT("InsufficientSpace")) && Full.Staged.IsEmpty());
	NoWrite.Input.OutputRoot = Temp.Root / TEXT("not-a-directory");
	if (!TestTrue(TEXT("不可写输出夹具"), Temp.Save(NoWrite.Input.OutputRoot, TEXT("user")))) return false;
	TestTrue(TEXT("不可写路径被拒，用户文件保留"), Has(NoWrite.Run(), TEXT("CommitNotWritable"))
		&& NoWrite.Staged.IsEmpty() && IFileManager::Get().FileSize(*NoWrite.Input.OutputRoot) == 4);

	FRun ExistingDir(Temp), ExistingRow(Temp), Android(Temp);
	const FString Existing = Temp.Paths.GetVersionDir(ExistingDir.Input.TargetVersion, EPlatform::Windows) / TEXT("old.pak");
	if (!TestTrue(TEXT("未注册的同平台目标夹具"), Temp.Save(Existing, TEXT("old")))) return false;
	const auto OriginalHash = HashFile(Existing);
	TestTrue(TEXT("两个根中任意一个已存在均不得开始写入"), Has(ExistingDir.Run(), TEXT("TargetExists"))
		&& ExistingDir.Staged.IsEmpty() && OriginalHash == HashFile(Existing) && !FPaths::FileExists(Temp.Registry));
	FRun Alias(Temp, EKind::Patch);
	Alias.Input.TargetVersion = TEXT("2.0");
	TestTrue(TEXT("无表目录同样不允许补零别名"), Has(Alias.Run(), TEXT("TargetExists"))
		&& Alias.Staged.IsEmpty() && OriginalHash == HashFile(Existing));
	Android.Input.Platform = EPlatform::Android;
	Android.Input.TextureFormat = EHotUpdateBuildTextureFormat::ASTC;
	TestTrue(TEXT("Android 切换纹理不绕过同平台检查"),
		Temp.Save(Temp.Paths.GetVersionDir(Android.Input.TargetVersion, EPlatform::Android,
			EHotUpdateBuildTextureFormat::ETC2) / TEXT("existing"), TEXT("etc"))
		&& Has(Android.Run(), TEXT("TargetExists")) && Android.Staged.IsEmpty());
	ExistingRow.Input.TargetVersion = TEXT("4.0.0");
	TestTrue(TEXT("仅有注册表记录或补零别名也阻断"), Temp.AppendExternal(TEXT("4.0"), EPlatform::Windows)
		&& Has(ExistingRow.Run(), TEXT("TargetExists")) && ExistingRow.Staged.IsEmpty());
	FRun Occupied(Temp, EKind::Patch);
	Occupied.Input.TargetVersion = TEXT("5.0.0");
	FString Foreign;
	Occupied.BeforeBegin = [&](FHotUpdateBuildContext& Context)
	{
		Foreign = Temp.Paths.GetVersionsRootDir() / Occupied.Input.TargetVersion
			/ (TEXT(".hu-stage-") + Context.RunId.ToString(EGuidFormats::Digits)) / TEXT("owner");
		TestTrue(TEXT("模拟同名暂存已被占用"), Temp.Save(Foreign, TEXT("other")));
	};
	TestTrue(TEXT("即使名称中有本轮 RunId，也不复用已有暂存"),
		Has(Occupied.Run(), TEXT("StageCreateFailed")) && Occupied.Staged.IsEmpty() && IFileManager::Get().FileSize(*Foreign) == 5);

	FSandbox Other;
	if (!TestTrue(TEXT("独立写锁竞争者"), Other.bOwned)) return false;
	FHotUpdateBuildRequest Input;
	Input.OutputRoot = Temp.Paths.GetVersionsRootDir();
	FHotUpdatePipelineCallbacks Hooks;
	Hooks.Execute = [](const auto&, auto&, const auto&) { return FHotUpdateStepResult{ EAction::Continue }; };
	FHotUpdateBuildPipeline Holder(Input, MakeShared<FTool>(), EHotUpdateRunMode::Build, MoveTemp(Hooks), Other.Root);
	FRun Busy(Temp), Retry(Temp);
	Busy.Input.TargetVersion = Retry.Input.TargetVersion = TEXT("3.0.0");
	if (!TestTrue(TEXT("项目不同但独立基线被占用，新首包未开始写文件"), Holder.Advance()
		&& Has(Busy.Run(), TEXT("Busy")) && Busy.Staged.IsEmpty() && !Holder.GetCancellation().IsCancellationRequested())) return false;
	Holder.GetCancellation().RequestCancel();
	TestTrue(TEXT("释放第二根锁后重试成功"), Holder.Run().Status == EStatus::Cancelled && Retry.Run().Status == EStatus::Succeeded
		&& Retry.ReadBack.Contains(TEXT("4.0"), EPlatform::Windows));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateLocalCommitVerification, "HotUpdate.Core.LocalCommit.VerifyBeforePublish",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateLocalCommitVerification::RunTest(const FString&)
{
	using namespace HotUpdateCommitTests;
	const TCHAR* Expected[] = {
		TEXT("UnexpectedCommitFile"), TEXT("MissingCommitFile"), TEXT("InvalidCommitArtifacts"), TEXT("InvalidCommitArtifacts"),
		TEXT("InvalidCommitArtifacts"), TEXT("PlanStale"), TEXT("CommitFilesChanged"), TEXT("RegistryChanged"),
		TEXT("UnexpectedCommitFile")
	};
	for (int32 I = 0; I < UE_ARRAY_COUNT(Expected); ++I)
	{
		FSandbox Temp;
		if (!TestTrue(TEXT("独立校验夹具"), Temp.bOwned)) return false;
		FRun Attempt(Temp, EKind::Patch);
		const FString UserText = TEXT("user");
		bool bInjected = false;
		Attempt.BeforePrepare = [&](FHotUpdateBuildContext& Context)
		{
			// 即使持有写锁，04 未关闭取消门前也不能提前提交。
			const auto Premature = FCommit::Commit(Context, [](FDiagnostics&) { return true; });
			TestTrue(TEXT("非提交步骤拒绝提交"), !Premature.bCommitted && Premature.Action == EAction::Failed
				&& !Premature.Diagnostics.IsEmpty() && Premature.Diagnostics[0].Code == TEXT("InvalidCommitState"));
			switch (I)
			{
			case 0: bInjected = Temp.Save(Attempt.Paths.StagedVersion / TEXT("extra.txt"), UserText); break;
			case 1: bInjected = IFileManager::Get().Delete(*Attempt.Staged[0]); break;
			case 2: Context.Artifacts.FileManifestPath = Attempt.Staged[0]; bInjected = true; break;
			case 3: Context.Artifacts.PrimaryContainerPath = Attempt.Staged.Last(); bInjected = true; break;
			case 4: Context.Artifacts.PrimaryContainerPath = Attempt.Paths.FinalVersion / TEXT("Paks/../Paks/Test_P.pak"); bInjected = true; break;
			case 5: Attempt.bRevalidate = false; bInjected = true; break;
			case 7: bInjected = Temp.AppendExternal(TEXT("8.0.0")); break;
			case 8:
				Temp.EmptyDirs.Add(Attempt.Paths.StagedOutput / TEXT("not-mine"));
				bInjected = IFileManager::Get().MakeDirectory(*Temp.EmptyDirs.Last());
				break;
			}
		};
		Attempt.Fault = [&](EPoint Point, int32, const auto&)
		{
			if (I == 6 && Point == EPoint::Prepared) bInjected = Temp.Save(Attempt.Staged.Last(), TEXT("changed"));
			return EFault::None;
		};
		const auto Failed = Attempt.Run();
		if (!TestTrue(Expected[I], bInjected && Failed.Status == EStatus::Failed && Has(Failed, FName(Expected[I]))
			&& !FPaths::DirectoryExists(Attempt.Paths.FinalVersion) && FPaths::FileExists(Temp.Registry) == (I == 7)
			&& Attempt.Completions == 1 && Attempt.Commits == (I == 5 || I == 6 ? 1 : 0))) return false;
		if (!Twice(*this, Temp, true)) return false;
		FRun Retry(Temp, EKind::Patch);
		TestTrue(TEXT("校验失败不发布，旧暂存不复用；再次构建保留外部记录"), Retry.Run().Status == EStatus::Succeeded
			&& Retry.Intact(true, true) && Retry.Paths.StagedVersion != Attempt.Paths.StagedVersion
			&& (I != 7 || Retry.ReadBack.Contains(TEXT("8.0.0"), EPlatform::Linux)));
		if (I == 0) TestEqual(TEXT("未删除插入的用户文件"),
			IFileManager::Get().FileSize(*(Attempt.Paths.StagedVersion / TEXT("extra.txt"))), int64(4));
		if (I == 8) TestTrue(TEXT("未发布或移除未知的空目录"),
			FPaths::DirectoryExists(Attempt.Paths.StagedOutput / TEXT("not-mine")));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateLocalCommitTampering, "HotUpdate.Core.LocalCommit.UnknownOwnership",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateLocalCommitTampering::RunTest(const FString&)
{
	using namespace HotUpdateCommitTests;
	for (int32 I = 0; I < 7; ++I)
	{
		FSandbox Temp;
		if (!TestTrue(TEXT("独立恢复夹具"), Temp.bOwned)) return false;
		FRun Attempt(Temp);
		Attempt.Fault = [I](EPoint Point, int32 Index, const auto&)
		{
			const bool bStop = I == 6 ? Point == EPoint::AfterReplace : Point == EPoint::AfterRename && Index == 0;
			return bStop ? EFault::Interrupt : EFault::None;
		};
		if (!TestTrue(TEXT("准备确切归属的中断现场"), Attempt.Run().Status == EStatus::Failed
			&& Attempt.Intact(true, I == 6))) return false;
		if (I == 0)
		{
			FRun Preview(Temp);
			TArray<FString> Pending, StillPending;
			if (!TestTrue(TEXT("即使存在未完成记录也不能由预览恢复"),
				Inventory(Temp.Root, Pending) && Has(Preview.Run(EHotUpdateRunMode::Preview), TEXT("NoWriteAccess"))
				&& Inventory(Temp.Root, StillPending) && Pending == StillPending)) return false;
		}
		const FString User = Attempt.Paths.FinalOutput / TEXT("user.txt");
		switch (I)
		{
		case 0:
			if (!Temp.Save(User, TEXT("untouched"))) return false;
			break;
		case 1:
			// 另一根在暂存时被同大小替换：必须在移动第一根前就发现。
			if (!Temp.Save(Attempt.Staged.Last(), TEXT("changed"))) return false;
			break;
		case 2:
		{
			// 完全相同的名字和内容，目录实体已换掉。原件只在本轮独占测试根内改名。
			const FString Moved = Temp.Root / TEXT("original");
			const FString& Dir = Attempt.Paths.FinalOutput;
			const FString Id = HotUpdateLocal::Identity(Dir, true);
			if (!TestTrue(TEXT("隔离夹具内替换目录"), FPaths::IsUnderDirectory(Dir, Temp.Root)
				&& FPaths::IsUnderDirectory(Moved, Temp.Root) && HotUpdateLocal::RenameExclusive(Dir, Moved, Id, true)
				&& Temp.Save(Dir / TEXT("Game.exe"), TEXT("game")) && Temp.Save(Dir / TEXT("Game/Config.ini"), TEXT("cfg"))
				&& Id != HotUpdateLocal::Identity(Dir, true))) return false;
			Temp.Written.Add(Moved / TEXT("Game.exe"));
			Temp.Written.Add(Moved / TEXT("Game/Config.ini"));
			break;
		}
		case 3:
			if (!Temp.Save(Attempt.Paths.FinalVersion / TEXT("user.pak"), TEXT("occupied"))) return false;
			break;
		case 4:
		{
			TArray<FString> Records;
			if (!HotUpdateLocal::ListDirectory(Temp.Journals, Records) || Records.Num() != 1
				|| !Temp.Save(Temp.Journals / Records[0], TEXT("{}"))) return false;
			break;
		}
		case 5:
			if (!Temp.AppendExternal(TEXT("7.0.0"))) return false;
			break;
		case 6:
			if (!Temp.Save(Attempt.Final.Last(), TEXT("changed"))) return false;
			break;
		}
		const FName Code = I == 2 || I == 3 ? FName(TEXT("CommitOwnershipUnknown"))
			: I == 4 ? FName(TEXT("InvalidCommitJournal")) : I == 5 ? FName(TEXT("CommitRecoveryConflict"))
			: FName(TEXT("CommitFilesChanged"));
		if (!Twice(*this, Temp, false, Code)) return false;
		FRun Blocked(Temp);
		TArray<FString> Before, After;
		if (!TestTrue(TEXT("归属冲突时新写任务也被拒，未移动或覆盖任一内容"),
			Inventory(Temp.Root, Before) && Blocked.Run().Status == EStatus::Failed && Blocked.Staged.IsEmpty()
			&& Inventory(Temp.Root, After) && Before == After)) return false;
		if (I == 0)
		{
			// 仅测试夹具主动取走刚插入的文件，恢复器不删除。
			if (!TestTrue(TEXT("归属恢复后允许自动隔离并重新构建"),
				IFileManager::Get().FileSize(*User) == 9 && IFileManager::Get().Delete(*User)
				&& Twice(*this, Temp, true, TEXT("CommitIsolated")) && Attempt.Intact(false, false))) return false;
			FRun Retry(Temp);
			TestTrue(TEXT("重新构建成功"), Retry.Run().Status == EStatus::Succeeded && Retry.Intact(true, true));
		}
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateLocalCommitRegistryRace, "HotUpdate.Core.LocalCommit.RegistryRace",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateLocalCommitRegistryRace::RunTest(const FString&)
{
	using namespace HotUpdateCommitTests;
	for (auto Gate : { EPoint::BeforeReplace, EPoint::AfterReplace })
	{
		FSandbox Temp;
		if (!TestTrue(TEXT("独立注册冲突夹具"), Temp.bOwned)) return false;
		FRun Attempt(Temp);
		bool bEdited = false;
		FSnapshot External, Actual;
		Attempt.Fault = [&](EPoint Point, int32, const auto&)
		{
			if (Point == Gate) bEdited = Temp.AppendExternal(TEXT("7.0.0")) && Temp.Read(External);
			return EFault::None;
		};
		const auto Result = Attempt.Run();
		TestTrue(TEXT("外部变更不被覆盖，注册之前或之后都不能猜测归属"),
			bEdited && Result.Status == EStatus::Failed && Has(Result, TEXT("RegistryChanged"))
			&& Twice(*this, Temp, false, TEXT("CommitRecoveryConflict")) && Temp.Read(Actual)
			&& Actual.Digest == External.Digest && Actual.Contains(TEXT("7.0.0"), EPlatform::Linux)
			&& Actual.Contains(Attempt.Input.TargetVersion, EPlatform::Windows) == (Gate == EPoint::AfterReplace)
			&& Attempt.Intact(true, true));
	}
#if PLATFORM_WINDOWS
	for (bool bLostRead : { false, true })
	{
		FSandbox Temp;
		if (!TestTrue(TEXT("独立文件锁夹具"), Temp.bOwned)) return false;
		FRun Old(Temp), Attempt(Temp);
		Old.Input.TargetVersion = TEXT("1.0.0");
		if (!TestTrue(TEXT("实际写入并读回旧版本"), Old.Run().Status == EStatus::Succeeded)) return false;
		if (bLostRead) Attempt.ReadBack = Old.ReadBack;
		HANDLE Lock = INVALID_HANDLE_VALUE;
		Attempt.Fault = [&](EPoint Point, int32, const auto&)
		{
			if (Point != (bLostRead ? EPoint::AfterReplace : EPoint::BeforeReplace)) return EFault::None;
			// 只制造共享模式冲突，不经另一个读写实现修改注册表。
			Lock = ::CreateFileW(*Temp.Registry, GENERIC_READ, bLostRead ? 0 : FILE_SHARE_READ,
				nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
			return bLostRead ? EFault::Fail : EFault::None;
		};
		const auto Failed = Attempt.Run();
		const bool bLocked = Lock != INVALID_HANDLE_VALUE;
		if (bLocked) ::CloseHandle(Lock);
		if (!TestTrue(TEXT("实际替换或再读取遭拒，未误报成功"), bLocked && Failed.Status == EStatus::Failed
			&& Has(Failed, bLostRead ? FName(TEXT("RegistryReadFailed")) : FName(TEXT("RegistryReplaceFailed")))
			&& Old.Intact(true, true) && Attempt.Intact(bLostRead, bLostRead))) return false;
		FSnapshot Active;
		if (!TestTrue(TEXT("释放锁后仅确认实际生效的表"), Twice(*this, Temp, true)
			&& Temp.Read(Active) && Active.Contains(TEXT("1.0.0"), EPlatform::Windows)
			&& Active.Contains(Attempt.Input.TargetVersion, EPlatform::Windows) == bLostRead
			&& Old.ReadBack.Digest == Attempt.ReadBack.Digest && Old.ReadBack.OriginalBytes == Attempt.ReadBack.OriginalBytes)) return false;
		FRun Retry(Temp);
		const auto Retried = Retry.Run();
		TestTrue(TEXT("实际替换失败可重新构建；不确定但生效时禁止再发布"),
			bLostRead ? Has(Retried, TEXT("TargetExists")) : Retried.Status == EStatus::Succeeded);
	}
#endif
	return true;
}

#endif
