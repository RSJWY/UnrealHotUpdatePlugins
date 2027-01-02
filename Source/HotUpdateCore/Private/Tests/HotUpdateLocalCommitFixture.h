// Copyright czm. All Rights Reserved.

#pragma once

#if WITH_DEV_AUTOMATION_TESTS

#include "Build/HotUpdateLocalCommitInternal.h"
#include "Misc/AutomationTest.h"
#include "Misc/SecureHash.h"
#include "Tests/HotUpdatePipelineTestTrace.h"

namespace HotUpdateCommitTests
{
	using EKind = EHotUpdateBuildKind;
	using EPlatform = EHotUpdateBuildPlatform;
	using EStatus = EHotUpdateBuildStatus;
	using EAction = EHotUpdateStepAction;
	using EPoint = EHotUpdateCommitPoint;
	using EFault = EHotUpdateCommitFault;
	using FCommit = FHotUpdateLocalCommit;
	using FDiagnostics = TArray<FHotUpdateDiagnostic>;
	using FSnapshot = FHotUpdateRegistrySnapshot;

	struct FTool final : IHotUpdateContainerTool
	{
		virtual FHotUpdateContainerToolResult Build(const FHotUpdateContainerToolInput&) override { return {}; }
	};

	inline bool Has(const FHotUpdateBuildOutcome& Result, FName Code)
	{
		return Result.Diagnostics.ContainsByPredicate([=](const auto& Item) { return Item.Code == Code; });
	}

	inline FString HashFile(const FString& Path)
	{
		TArray<uint8> Data;
		if (!FFileHelper::LoadFileToArray(Data, *Path, FILEREAD_Silent)) return {};
		return FSHA1::HashBuffer(Data.GetData(), Data.Num()).ToString().ToLower();
	}

	// 独立于提交器的记录格式，比较每个目录（含空目录）、实体 ID 和文件原始字节。
	inline bool Inventory(const FString& Root, TArray<FString>& Rows)
	{
		TArray<FString> Names;
		if (!HotUpdateLocal::ListDirectory(Root, Names)) return false;
		Names.Sort();
		for (const FString& Name : Names)
		{
			const FString Path = Root / Name;
			const bool bDir = FPaths::DirectoryExists(Path);
			const FString Id = HotUpdateLocal::Identity(Path, bDir);
			const FString Digest = bDir ? TEXT("directory") : HashFile(Path);
			if (Id.IsEmpty() || Digest.IsEmpty()) return false;
			Rows.Add(Path + TEXT("|") + Id + TEXT("|") + Digest);
			if (bDir && !Inventory(Path, Rows)) return false;
		}
		return true;
	}

	struct FSandbox : HotUpdatePipelineEvidence::FRoot
	{
		FHotUpdateBuildPaths Paths{ Root / TEXT("Saved") };
		FString Registry = Paths.GetBuildRootDir() / TEXT("VersionRegistry.json");
		FString Journals = Paths.GetBuildRootDir() / TEXT("LocalCommits");
		TSet<FString> Runs;
		TArray<FString> EmptyDirs;

		~FSandbox()
		{
			if (!bOwned) return;
			// 夹具只登记本轮确实创建的文件和可确认的记录，不递归清根。
			TArray<FString> Names;
			HotUpdateLocal::ListDirectory(Journals, Names);
			for (const FString& Name : Names)
			{
				TArray<FString> Parts;
				if (Name.ParseIntoArray(Parts, TEXT("."), false) == 4 && Runs.Contains(Parts[0])
					&& Parts[3] == TEXT("json") && Parts[1] == HashFile(Journals / Name))
				{
					Written.AddUnique(Journals / Name);
				}
			}
			if (FPaths::FileExists(Registry)) Written.AddUnique(Registry);
			for (const FString& Dir : EmptyDirs)
			{
				if (FPaths::IsUnderDirectory(Dir, Root)) IFileManager::Get().DeleteDirectory(*Dir);
			}
			IFileManager::Get().DeleteDirectory(*Journals);
		}

		bool Read(FSnapshot& Out) const
		{
			FDiagnostics Diagnostics;
			return HotUpdateRegistry::Read(Paths, Out, Diagnostics) && !Out.Digest.IsEmpty();
		}

		// 模拟一个不遵守项目写锁的外部写者，依然使用唯一的注册表实现。
		bool AppendExternal(const FString& Version, EPlatform Platform = EPlatform::Linux)
		{
			FSnapshot Old, Current;
			FHotUpdateRegistryCandidate Candidate;
			FHotUpdateRegistryRecord Row;
			Row.VersionString = Version;
			Row.Platform = Platform;
			Row.CreatedTime = FDateTime::UtcNow();
			Row.FileManifestPath = Paths.GetVersionDir(Version, Platform) / TEXT("filemanifest.json");
			FDiagnostics Diagnostics;
			return Read(Old) && HotUpdateRegistry::Prepare(Old, Row, Candidate, Diagnostics)
				&& HotUpdateRegistry::Replace(Paths, Old, Candidate, Current, Diagnostics)
				&& Current.Contains(Version, Platform) && Current.Digest == Candidate.Digest;
		}
	};

	struct FRun
	{
		explicit FRun(FSandbox& InRoot, EKind Kind = EKind::Base)
			: Temp(InRoot)
		{
			Input.Kind = Kind;
			Input.TargetVersion = TEXT("2.0.0");
			if (Kind == EKind::Base) Input.OutputRoot = Temp.Root / TEXT("首包 Output");
			if (Kind == EKind::Patch) Input.ParentVersion = TEXT("1.0.0");
		}

		FSandbox& Temp;
		FHotUpdateBuildRequest Input;
		FHotUpdateCommitSpace Space;
		FHotUpdateLocalCommitPaths Paths;
		TArray<FString> Staged;
		TArray<FString> Final;
		TArray<FString> FileIds;
		TArray<FString> Hashes;
		FSnapshot ReadBack;
		int32 Completions = 0;
		int32 Commits = 0;
		int32 Steps = 0;
		bool bEmpty = false;
		bool bRecoveryOnly = false;
		bool bRevalidate = true;
		TFunction<void(FHotUpdateBuildContext&)> BeforeBegin;
		TFunction<void(FHotUpdateBuildContext&)> BeforePrepare;
		TFunction<EFault(EPoint, int32, const FHotUpdateBuildCancellation&)> Fault;

		bool Generate(FHotUpdateBuildContext& Context)
		{
			auto Empty = [&](const FString& Dir)
			{
				TArray<FString> Names;
				return HotUpdateLocal::ListDirectory(Dir, Names) && Names.IsEmpty()
					&& Dir.Contains(Context.RunId.ToString(EGuidFormats::Digits));
			};
			bEmpty = Empty(Paths.StagedOutput) && (Paths.StagedVersion.IsEmpty() || Empty(Paths.StagedVersion));
			if (!bEmpty) return false;
			auto Add = [&](const FString& Source, const FString& Target, const FString& Text)
			{
				if (!Temp.Save(Source, Text)) return false;
				Staged.Add(Source);
				Final.Add(Target);
				FileIds.Add(HotUpdateLocal::Identity(Source, false));
				Hashes.Add(HashFile(Source));
				return !FileIds.Last().IsEmpty() && !Hashes.Last().IsEmpty();
			};
			auto& Artifacts = Context.Artifacts;
			if (Input.Kind == EKind::Base)
			{
				Artifacts.ExecutablePath = Paths.FinalOutput / TEXT("Game.exe");
				if (!Add(Paths.StagedOutput / TEXT("Game.exe"), Artifacts.ExecutablePath, TEXT("game"))
					|| !Add(Paths.StagedOutput / TEXT("Game/Config.ini"), Paths.FinalOutput / TEXT("Game/Config.ini"), TEXT("cfg")))
					return false;
			}
			if (Input.Kind != EKind::Custom)
			{
				for (const TCHAR* File : { TEXT("filemanifest.json"), TEXT("manifest.json") })
				{
					if (!Add(Paths.StagedVersion / File, Paths.FinalVersion / File, TEXT("{}"))) return false;
				}
			}
			const FString Pak = Input.Kind == EKind::Custom ? TEXT("Custom_P.pak") : TEXT("Paks/Test_P.pak");
			const FString Dir = Input.Kind == EKind::Custom ? Paths.StagedOutput : Paths.StagedVersion;
			Artifacts.PrimaryContainerPath = (Input.Kind == EKind::Custom ? Paths.FinalOutput : Paths.FinalVersion) / Pak;
			Artifacts.ContainerSize = 7;
			Artifacts.AssetCount = 2;
			Artifacts.Files.Add({ Artifacts.PrimaryContainerPath, 7 });
			return Add(Dir / Pak, Artifacts.PrimaryContainerPath, TEXT("payload"));
		}

		bool Intact(bool bOutput, bool bVersion) const
		{
			if (Staged.IsEmpty() || FPaths::DirectoryExists(Paths.FinalOutput) != bOutput
				|| (!Paths.FinalVersion.IsEmpty() && FPaths::DirectoryExists(Paths.FinalVersion) != bVersion)) return false;
			for (int32 I = 0; I < Staged.Num(); ++I)
			{
				const bool bPublished = FPaths::IsUnderDirectory(Staged[I], Paths.StagedOutput) ? bOutput : bVersion;
				const FString& Path = bPublished ? Final[I] : Staged[I];
				if (FileIds[I] != HotUpdateLocal::Identity(Path, false) || Hashes[I] != HashFile(Path)
					|| !HotUpdateLocal::Missing(bPublished ? Staged[I] : Final[I])) return false;
			}
			return true;
		}

		FHotUpdateStepResult Execute(const FHotUpdateBuildStep& Step, FHotUpdateBuildContext& Context,
			const FHotUpdateBuildCancellation& Cancellation)
		{
			FHotUpdateStepResult Result;
			++Steps;
			if (Steps == 1)
			{
				if (Fault)
				{
					FCommit::SetTestHook(Context, [this, &Cancellation](EPoint Point, int32 Index)
					{
						return Fault(Point, Index, Cancellation);
					});
				}
				if (BeforeBegin) BeforeBegin(Context);
				if (!FCommit::Recover(Context, Result.Diagnostics)) return Result;
			}
			if (Step.Role == EHotUpdateStepRole::Analysis)
			{
				if (bRecoveryOnly)
				{
					Result.Action = EAction::StopNoChanges;
					return Result;
				}
				if (!FCommit::Begin(Context, Paths, Result.Diagnostics, Space) || !Generate(Context)) return Result;
			}
			if (Step.StepId == TEXT("ValidateRelease") || Step.StepId == TEXT("ValidateCustomOutput"))
			{
				if (BeforePrepare) BeforePrepare(Context);
				if (!FCommit::Prepare(Context, Staged, Result.Diagnostics)) return Result;
			}
			if (Step.Role == EHotUpdateStepRole::Commit)
			{
				++Commits;
				return FCommit::Commit(Context, [this](FDiagnostics&) { return bRevalidate; }, &ReadBack);
			}
			Result.Action = EAction::Continue;
			return Result;
		}

		FHotUpdateBuildOutcome Run(EHotUpdateRunMode Mode = EHotUpdateRunMode::Build)
		{
			FHotUpdatePipelineCallbacks Hooks;
			Hooks.Execute = [this](const auto& Step, auto& Context, const auto& Cancellation)
			{
				return Execute(Step, Context, Cancellation);
			};
			Hooks.OnComplete = [this](const auto&) { ++Completions; };
			FHotUpdateBuildPipeline Pipeline(Input, MakeShared<FTool>(), Mode, MoveTemp(Hooks), Temp.Root);
			Temp.Runs.Add(Pipeline.GetRunId().ToString(EGuidFormats::Digits));
			auto Result = Pipeline.Run();
			Pipeline.Advance();
			for (int32 I = 0; I < Final.Num(); ++I)
			{
				if (HotUpdateLocal::Identity(Final[I], false) == FileIds[I]) Temp.Written.AddUnique(Final[I]);
			}
			if (!Paths.StagedOutput.IsEmpty()) Temp.EmptyDirs.AddUnique(Paths.StagedOutput);
			if (Input.Kind == EKind::Base && !Paths.StagedOutput.IsEmpty())
				Temp.EmptyDirs.AddUnique(FPaths::GetPath(Paths.StagedOutput));
			if (!Paths.StagedVersion.IsEmpty()) Temp.EmptyDirs.AddUnique(Paths.StagedVersion);
			return Result;
		}
	};

	inline bool Twice(FAutomationTestBase& Test, FSandbox& Temp, bool bExpectSuccess, FName FirstCode = {})
	{
		TArray<FString> Before, First, Second;
		if (!Test.TestTrue(TEXT("重启前完整目录快照"), Inventory(Temp.Root, Before))) return false;
		FRun A(Temp), B(Temp);
		A.bRecoveryOnly = B.bRecoveryOnly = true;
		const auto One = A.Run();
		if (!Test.TestTrue(TEXT("第一次恢复后的证据"), Inventory(Temp.Root, First))) return false;
		const auto Two = B.Run();
		const EStatus Expected = bExpectSuccess ? EStatus::NoChanges : EStatus::Failed;
		Test.AddInfo(FString::Printf(TEXT("K5 Recover first=%s second=%s status=%d/%d"),
			*One.RunId.ToString(), *Two.RunId.ToString(), int32(One.Status), int32(Two.Status)));
		return Test.TestTrue(TEXT("两个独立执行器恢复，终态各一次、第二次无移动/写表且所有文件和目录身份不变"),
			One.Status == Expected && Two.Status == Expected && One.RunId != Two.RunId
			&& (FirstCode.IsNone() || Has(One, FirstCode)) && (bExpectSuccess || Before == First)
			&& A.Completions == 1 && B.Completions == 1 && A.Commits == 0 && B.Commits == 0
			&& Inventory(Temp.Root, Second) && First == Second
			&& (!bExpectSuccess || (!Has(Two, TEXT("CommitIsolated")) && !Has(Two, TEXT("CommitRecovered")))));
	}
}

#endif
