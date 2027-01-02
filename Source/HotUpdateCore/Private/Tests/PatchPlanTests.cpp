// Copyright czm. All Rights Reserved.

#include "Planning/PatchPlan.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Build/HotUpdateBuildContext.h"
#include "GenericPlatform/GenericPlatformFile.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformProcess.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/SecureHash.h"
#include "Snapshot/SourceFileReader.h"
#include "Templates/UniquePtr.h"
#include "Tests/PatchAnalysisFixture.h"
#include "Tests/PatchTestFiles.h"

namespace HotUpdatePlanTests
{
	using namespace HotUpdatePatchAnalysisTests;
	using FInputs = FHotUpdatePatchInputs;
	using FPlan = FHotUpdatePatchPlan;
	using FRows = TArray<FHotUpdateSnapshotChange>;
	using FInventory = TMap<FString, FString>;

	static TArray<FString> Keys(const FRows& Rows)
	{
		TArray<FString> Result;
		for (const auto& Row : Rows) Result.Add(Row.Key);
		return Result;
	}

	// 旧比较入口使用的 Core 投影。逐类双向核对，不让等量换键通过。
	static void CheckHistory(FAutomationTestBase& Test, const FInputs& In, const FHotUpdateSnapshotDiff& Preview)
	{
		FHotUpdateDiffOptions Options;
		Options.bHistoryOnly = true;
		const auto History = HotUpdateDiff::CompareSnapshots(In.Baseline.Source.Snapshot, In.Current, Options);
		if (!In.Current.IsComplete())
		{
			Test.TestTrue(TEXT("Incomplete history cannot project deletions"),
				History.Status == EHotUpdateDiffStatus::Blocked && History.Deleted.IsEmpty() && Preview.Deleted.IsEmpty());
			return;
		}
		Test.TestTrue(TEXT("History comparison available"), History.Status == EHotUpdateDiffStatus::Compared);
		const auto Compare = [&](const TCHAR* Group, const FRows& Old, const FRows& New)
		{
			const auto Check = [&](const TCHAR* Side, const FRows& A, const FRows& B)
			{
				for (const auto& Row : A)
				{
					const auto* Other = B.FindByPredicate([&](const auto& R)
						{ return R.Key.Equals(Row.Key, ESearchCase::CaseSensitive); });
					if (!Other || Row.Kind != Other->Kind || Row.OldHash != Other->OldHash || Row.NewHash != Other->NewHash
						|| Row.OldSize != Other->OldSize || Row.NewSize != Other->NewSize)
					{
						Test.AddError(FString::Printf(TEXT("%s %s %s (%s): %s"), Side, Group, *Row.Key,
							*Row.Reason.ToString(), Other ? TEXT("values differ") : TEXT("only on this side")));
					}
				}
			};
			Check(TEXT("History"), Old, New);
			Check(TEXT("Preview"), New, Old);
			Test.TestEqual(Group, New.Num(), Old.Num());
		};
		Compare(TEXT("Added"), History.Added, Preview.Added);
		Compare(TEXT("Modified"), History.Modified, Preview.Modified);
		Compare(TEXT("Unchanged"), History.Unchanged, Preview.Unchanged);
		// 历史侧的 AbsentFromManifest 只表示差集；预览必须按证据分流，不得改写其 Deleted。
		FRows Missing = Preview.Deleted;
		Missing.Append(Preview.OutOfScope);
		Missing.Append(Preview.Unknown);
		Test.TestFalse(TEXT("History absence is not a confirmed disk deletion"),
			History.Deleted.ContainsByPredicate([](const auto& Row) { return Row.Reason != TEXT("AbsentFromManifest"); }));
		Compare(TEXT("AbsentFromManifest"), History.Deleted, Missing);
		for (const auto& Row : Missing)
		{
			if (Row.Reason != TEXT("DeletionUnsupported"))
			{
				Test.AddInfo(FString::Printf(TEXT("History-only Deleted: %s -> %s (%s)"),
					*Row.Key, *Row.Reason.ToString(), *Row.Detail));
			}
		}
	}

	// 只在独占临时根内准备真实 UFS、旧表和迁移后的非默认基线。UE 包只用 03-C 的内存记录。
	struct FProject : HotUpdateBaselineTests::FTestDirectory
	{
		FProject() : FTestDirectory(FPlatformProcess::UserTempDir()) {}

		const FHotUpdateBuildPaths Paths{ Root / TEXT("Saved") };
		const FString Content = Root / TEXT("Content");
		const FString Tuning = Content / TEXT("Test/tuning.json");
		const FString UserIni = Root / TEXT("Saved/Config/WindowsEditor/EditorPerProjectUserSettings.ini");
		const FString LegacyTable = Paths.GetLegacyVersionRootDir() / TEXT("VersionRegistry.json");
		const FString Original = Paths.GetLegacyVersionRootDir() / TEXT("archive/1.0.0/Windows/filemanifest.json");
		const FString Moved = Paths.GetVersionsRootDir() / TEXT("archive/1.0.0/Windows/filemanifest.json");
		const FString CurrentText = TEXT(R"({"speed":125})");
		FString BaseText;
		FHotUpdateInputRules Rules;

		// 每次重新枚举，不按预览返回的键回读。
		FHotUpdateSourceSnapshot Scan(const FHotUpdateBuildRequest& Request, HotUpdateSnapshot::FSourceFileReader& Reader) const
		{
			FHotUpdateProjectInputs Inputs;
			Inputs.Rules = Rules;
			Inputs.Mounts.Add(TEXT("/Game"), Content);
			TArray<FString> Files;
			IFileManager::Get().FindFilesRecursive(Files, *(Content / TEXT("Test")), TEXT("*.json"), true, false);
			for (const auto& Path : Files)
			{
				Inputs.UFSFiles.Add({ Path, { { EHotUpdateInputOrigin::StageAsUFS, TEXT("/Game/Test") } } });
			}
			Inputs.Status = Files.IsEmpty() ? EHotUpdateInputStatus::Empty : EHotUpdateInputStatus::UFSOnly;
			return HotUpdateSnapshot::Build(Request, Inputs, Reader);
		}

		FInputs Collect(HotUpdateSnapshot::FSourceFileReader& Reader) const
		{
			FInputs In;
			In.Request.Kind = EHotUpdateBuildKind::Patch;
			In.Request.ParentVersion = TEXT("1.0.0");
			In.Request.TargetVersion = TEXT("1.0.1");
			In.Request.OutputRoot = Paths.GetVersionsRootDir();
			In.Baseline = FHotUpdatePatchBaselineResolver::Resolve(In.Request, Paths);
			In.Current = Scan(In.Request, Reader);
			RebuildGraph(In);
			return In;
		}

		FInputs Collect() const
		{
			HotUpdateSnapshot::FSourceFileReader Reader;
			return Collect(Reader);
		}

		static FString Manifest(const FHotUpdateSourceEntry& Entry)
		{
			return FString::Printf(TEXT(R"({"version":{"version":"1.0.0","platform":"Windows","assetFormat":"pak"},
				"baseVersion":"1.0.0","packageKind":0,"containers":[],
				"files":[{"filePath":"%s","fileSize":%lld,"fileHash":"%s"}]})"),
				*Entry.Key, Entry.SourceBytes, *Entry.SourceHash);
		}

		bool Prepare()
		{
			using namespace HotUpdateBaselineTests;
			Rules.StageAsUFSDirectories.Add(TEXT("/Game/Test"));
			if (!Save(Tuning, TEXT(R"({"speed":100})"))) return false;
			FHotUpdateBuildRequest Base;
			Base.TargetVersion = TEXT("1.0.0");
			HotUpdateSnapshot::FSourceFileReader Reader;
			const auto Source = Scan(Base, Reader);
			if (!Source.IsComplete() || Source.Entries.Num() != 1 || Source.Entries[0].Key != File) return false;
			BaseText = Manifest(Source.Entries[0]);
			return Save(Moved, BaseText) && Save(LegacyTable, Registry(Row(TEXT("1.0.0"), TEXT(""), 0, Original)))
				&& Save(Tuning, CurrentText) && Save(UserIni, TEXT("[HotUpdate.LastUsed.Diff]\nColumnWidth=120\n"))
				&& !FPaths::FileExists(Original) && Paths.RemapLegacyBuildPath(Original) == Moved
				&& Paths.FindBaseFileManifest(Base.TargetVersion, Base.Platform).IsEmpty();
		}

		bool SeedProtectedFiles()
		{
			return Save(Root / TEXT("Config/DefaultGame.ini"),
					TEXT("[/Script/EngineSettings.GeneralProjectSettings]\nProjectVersion=1.0.0\n"))
				&& Save(Root / TEXT("Config/DefaultEngine.ini"), TEXT("[URL]\nGameName=Test\n"))
				&& Save(Root / TEXT("Config/DefaultEditor.ini"), TEXT("[HotUpdate]\nEnabled=True\n"))
				&& Save(Root / TEXT("HotUpdate/HotUpdate.ini"), TEXT("[Behavior]\nUpdateMode=Local\n"))
				&& Save(Root / TEXT("Saved/HotUpdate/HotUpdate.ini"), TEXT("[Behavior]\nUpdateMode=Online\n"))
				&& Save(Root / TEXT("Intermediate/HotUpdateBasePackage.json"), TEXT(R"({"baseVersion":"1.0.0"})"))
				&& Save(Root / TEXT("Intermediate/MinimalPackageConfig.json"), TEXT(R"({"minimalPackage":true})"))
				&& Save(Paths.GetLegacyBaseBuildRootDir() / TEXT("archive/Windows/filemanifest.json"), BaseText)
				&& Save(Paths.GetBaseBuildRootDir() / TEXT("1.0.0/Windows/build.txt"), TEXT("base"))
				&& Save(Paths.GetLegacyVersionRootDir() / TEXT("1.0.0/Windows/history.txt"), TEXT("old version"))
				&& Save(Paths.GetVersionsRootDir() / TEXT("1.0.0/Windows/history.txt"), TEXT("new version"))
				&& Save(Paths.GetLegacyCustomPackagesRootDir() / TEXT("history.txt"), TEXT("legacy"))
				&& Save(Paths.GetCustomPackagesRootDir() / TEXT("history.txt"), TEXT("current"))
				&& Save(Paths.GetCookedPlatformDir(EHotUpdateBuildPlatform::Windows) / TEXT("cache.txt"), TEXT("Cook"))
				&& Save(Paths.GetIoStoreCookRootDir() / TEXT("Windows/cache.txt"), TEXT("IoStore"))
				&& Save(Root / TEXT("Saved/HotUpdate/Records/previous.json"), TEXT(R"({"version":"1.0.0"})"))
				&& Save(Root / TEXT("Publish/latest.json"), TEXT(R"({"version":"1.0.0"})"));
		}

		bool Inventory(FInventory& Out) const
		{
			// 包括空目录和新增路径；无法读完任一文件时不接受两个同样残缺的摘要。
			int32 Files = 0;
			const bool bComplete = bOwned && IFileManager::Get().IterateDirectoryStatRecursively(*Root,
				[&](const TCHAR* Path, const FFileStatData& Stat)
				{
					if (!Stat.bIsValid || !FPaths::IsUnderDirectory(Path, Root)) return false;
					FString Value = TEXT("directory");
					if (!Stat.bIsDirectory)
					{
						TArray<uint8> Bytes;
						if (!FFileHelper::LoadFileToArray(Bytes, Path) || Bytes.Num() != Stat.FileSize) return false;
						Value = FSHA1::HashBuffer(Bytes.GetData(), Bytes.Num()).ToString()
							+ FString::Printf(TEXT(":%lld:%lld"), Stat.FileSize, Stat.ModificationTime.GetTicks());
						++Files;
					}
					Out.Add(Path, MoveTemp(Value));
					return true;
				});
			return bComplete && Files == Written.Num();
		}
	};

	// 执行替身只属于测试宿主。与预览使用同一冻结请求、工具和计划；不向纯函数添加执行接口。
	struct FEffects final : IHotUpdateContainerTool
	{
		explicit FEffects(FProject& InProject) : Project(InProject) {}
		FProject& Project;
		TMap<FString, int32> Calls;

		bool Record(const FString& Step, const FString& Payload)
		{
			++Calls.FindOrAdd(Step);
			return !Payload.IsEmpty() && Project.Save(Project.Root / TEXT("Control") / (Step + TEXT(".txt")), Payload);
		}

		virtual FHotUpdateContainerToolResult Build(const FHotUpdateContainerToolInput& Input) override
		{
			FHotUpdateContainerToolResult Result;
			Result.FileCount = Input.AssetPaths.Num();
			Result.bSuccess = Record(TEXT("UnrealPak"), FString::Join(Input.AssetPaths, TEXT("\n")));
			return Result;
		}

		void Execute(FHotUpdateBuildContext& Context)
		{
			const auto& Plan = *Context.Plan;
			if (Plan.Status != EStatus::Ready) return;
			if (Plan.bCompile && !Record(TEXT("Compile"), Context.Request->TargetVersion)) return;
			if (Plan.CookMode == ECook::Incremental && !Record(TEXT("Cook"), FString::Join(Plan.PackagesToCook, TEXT("\n")))) return;
			FHotUpdateContainerToolInput Tool;
			Tool.Options = Context.Request->Container;
			Tool.Options.Mode = Plan.EffectiveMode;
			Tool.AssetPaths = Plan.PackagesToPack;
			Tool.AssetPaths.Append(Plan.FilesToPack);
			Tool.OutputPath = Context.ResolvedPaths.VersionDirectory / TEXT("Patch");
			Context.ToolResult = Context.ContainerTool->Build(Tool);
			if (!Context.ToolResult->bSuccess || !Record(TEXT("WriteVersion"), Plan.Identity.GetRegistryBaseVersion())) return;
			if (!Record(TEXT("Install"), Plan.Identity.TargetVersion) || !Record(TEXT("Publish"), Tool.OutputPath)) return;
			Record(TEXT("SaveSettings"), Context.Request->OutputRoot);
		}

		void Check(FAutomationTestBase& Test, int32 Expected) const
		{
			for (const TCHAR* Step : { TEXT("Compile"), TEXT("Cook"), TEXT("UnrealPak"), TEXT("WriteVersion"),
				TEXT("Install"), TEXT("Publish"), TEXT("SaveSettings") })
			{
				Test.TestEqual(FString(Expected ? TEXT("Positive control: ") : TEXT("No call: ")) + Step,
					Calls.FindRef(Step), Expected);
			}
		}
	};

	enum class EGoal { Preview, Build };

	struct FRun
	{
		FAutomationTestBase& Test;
		FProject Project;
		TSharedRef<FEffects> Effects = MakeShared<FEffects>(Project);

		explicit FRun(FAutomationTestBase& InTest) : Test(InTest)
		{
			// 正控只在准备阶段写 Control/*.txt；实测区间保留并监视这些文件。
			Invoke(Sample(), EGoal::Build);
			Effects->Check(Test, 1);
			FString Packed;
			Test.TestTrue(TEXT("Control tool received the generated UE pack set, not the cook closure"),
				Project.Written.Num() == 7 && FFileHelper::LoadFileToString(Packed, *(Project.Root / TEXT("Control/UnrealPak.txt")))
				&& Packed == Hero + TEXT("\n") + Icon);
			Effects->Calls.Reset();
		}

		FPlan Invoke(FInputs In, EGoal Goal)
		{
			In.Request.OutputRoot = Project.Paths.GetVersionsRootDir();
			FHotUpdateBuildContext Context(MakeShared<FHotUpdateBuildRequest>(In.Request), Effects);
			Context.ResolvedPaths.VersionDirectory = Project.Paths.GetVersionDir(In.Request.TargetVersion, In.Request.Platform);
			Context.SourceSnapshot = MakeShared<FHotUpdateSourceSnapshot>(MoveTemp(In.Current));
			Context.Plan = MakeShared<FPlan>(HotUpdatePlanning::AnalyzePatch(*Context.Request, In.Baseline,
				*Context.SourceSnapshot, In.Graph, In.Evidence));
			if (Goal == EGoal::Build) Effects->Execute(Context);
			else
			{
				Test.TestTrue(TEXT("No tool result, artifacts or request mutation"),
					!Context.ToolResult.IsSet() && Context.Artifacts.Files.IsEmpty() && *Context.Request == In.Request);
				Test.TestFalse(TEXT("No new version directory"), FPaths::DirectoryExists(Context.ResolvedPaths.VersionDirectory));
			}
			return *Context.Plan;
		}

		FPlan Observe(TFunctionRef<FPlan()> Action)
		{
			FInventory Before, After;
			Test.TestTrue(TEXT("Complete pre-preview inventory"), Project.Inventory(Before));
			const auto Plan = Action();
			Effects->Check(Test, 0);
			Test.TestTrue(TEXT("Complete post-preview inventory"), Project.Inventory(After));
			for (const auto& Pair : Before)
			{
				Test.TestEqual(*Pair.Key, After.FindRef(Pair.Key), Pair.Value);
			}
			for (const auto& Pair : After)
			{
				if (!Before.Contains(Pair.Key)) Test.AddError(TEXT("Unexpected preview output: ") + Pair.Key);
			}
			return Plan;
		}

		FPlan Preview(TFunctionRef<FInputs()> Read)
		{
			return Observe([&]
			{
				const auto In = Read();
				const auto Plan = Invoke(In, EGoal::Preview);
				CheckHistory(Test, In, Plan.Diff);
				return Plan;
			});
		}

		FPlan Preview(const FInputs& In)
		{
			return Preview([&] { return In; });
		}
	};

	static FInputs Unchanged()
	{
		auto In = Sample(1, 2);
		In.Current = In.Baseline.Source.Snapshot;
		In.Current.Version = In.Request.TargetVersion;
		RebuildGraph(In);
		return In;
	}

	static FInputs WithoutTuning(FInputs In)
	{
		In.Current.Entries.RemoveAll([](const auto& Entry) { return Entry.Key == File; });
		In.Evidence.Missing.Add(File, { EHotUpdateMissingFact::ConfirmedDeleted, TEXT("original name removed") });
		RebuildGraph(In);
		return In;
	}

	static bool DeletionBlocked(const FPlan& Plan)
	{
		return Plan.Status == EStatus::Blocked && Plan.Diff.Status == EHotUpdateDiffStatus::Blocked
			&& Has(Plan, TEXT("DeletionUnsupported"), File) && !Has(Plan, TEXT("NoChanges"))
			&& Keys(Plan.Diff.Deleted) == TArray<FString>({ File }) && Plan.Diff.Deleted[0].OldHash == TEXT("t1")
			&& Plan.Diff.Deleted[0].Reason == TEXT("DeletionUnsupported")
			&& !Plan.bCompile && Plan.PackagesToPack.IsEmpty() && Plan.FilesToPack.IsEmpty();
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdatePlanAddModify, "HotUpdate.Core.Plan.AddModify",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdatePlanAddModify::RunTest(const FString& Parameters)
{
	using namespace HotUpdatePlanTests;
	FRun Run(*this);
	const auto First = Run.Preview(Sample());
	TestTrue(TEXT("0 -> 1: Icon added, Hero modified; Body cooked but already supplied"),
		First.Status == EStatus::Ready && First.bCompile && First.CookMode == ECook::Incremental
		&& Keys(First.Diff.Added) == TArray<FString>({ Icon }) && Keys(First.Diff.Modified) == TArray<FString>({ Hero })
		&& Keys(First.Diff.Unchanged) == TArray<FString>({ Body, Map, File }) && First.Diff.Deleted.IsEmpty()
		&& First.Providers.FindRef(Body).Kind == EProvider::Base && First.PackagesToCook == TArray<FString>({ Body, Hero, Icon })
		&& First.PackagesToPack == TArray<FString>({ Hero, Icon }) && First.FilesToPack.IsEmpty());
	const auto Direct = Run.Preview(Sample(0, 2));
	TestTrue(TEXT("Direct 0 -> 2 includes both modifications without inheriting 1"),
		Direct.Status == EStatus::Ready && Keys(Direct.Diff.Added) == TArray<FString>({ Icon })
		&& Keys(Direct.Diff.Modified) == TArray<FString>({ Hero, File })
		&& Keys(Direct.Diff.Unchanged) == TArray<FString>({ Body, Map }) && Direct.Diff.Deleted.IsEmpty()
		&& Direct.PackagesToPack == First.PackagesToPack && Direct.FilesToPack == TArray<FString>({ File })
		&& Direct.InheritedContainers.IsEmpty());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdatePlanExternalOnly, "HotUpdate.Core.Plan.ExternalOnly",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdatePlanExternalOnly::RunTest(const FString& Parameters)
{
	using namespace HotUpdatePlanTests;
	FRun Run(*this);
	const auto In = Sample(1, 2);
	const auto Plan = Run.Preview(In);
	if (!TestEqual(TEXT("One container in baseline"), In.Baseline.Source.Manifest->Containers.Num(), 1)) return false;
	const auto& Previous = In.Baseline.Source.Manifest->Containers[0];
	TestTrue(TEXT("1 -> 2: only tuning, no implicit Full, retain complete historical container"),
		Plan.Status == EStatus::Ready && Plan.Identity.ParentVersion == TEXT("1.0.1")
		&& Plan.Identity.RootBaseVersion == TEXT("1.0.0") && Plan.Identity.TargetVersion == TEXT("1.0.2")
		&& Plan.Diff.Added.IsEmpty() && Plan.Diff.Deleted.IsEmpty() && Keys(Plan.Diff.Modified) == TArray<FString>({ File })
		&& Keys(Plan.Diff.Unchanged) == TArray<FString>({ Body, Hero, Icon, Map })
		&& !Plan.bCompile && Plan.CookMode == ECook::None && Plan.PackagesToCook.IsEmpty() && Plan.RequiredCookOutputs.IsEmpty()
		&& Plan.PackagesToPack.IsEmpty() && Plan.FilesToPack == TArray<FString>({ File })
		&& Plan.EffectiveMode == EMode::Pak && Plan.Identity.AssetFormat == EMode::IoStore
		&& Plan.Providers.FindRef(Hero).Kind == EProvider::Historical);
	if (!TestEqual(TEXT("One inherited container"), Plan.InheritedContainers.Num(), 1)) return false;
	const auto& Kept = Plan.InheritedContainers[0];
	// FHotUpdateContainerInfo::operator== 仅比较名称。
	TestTrue(TEXT("Source version, file triples and companion order survive"),
		Kept.ContainerName == Previous.ContainerName && Kept.ContainerType == Previous.ContainerType
		&& Kept.OriginVersion == TEXT("1.0.1") && Kept.PakFile == Previous.PakFile
		&& Kept.UtocFile == Previous.UtocFile && Kept.UcasFile == Previous.UcasFile
		&& Kept.AdditionalFiles.Num() == 2 && Kept.AdditionalFiles == Previous.AdditionalFiles);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdatePlanNoChanges, "HotUpdate.Core.Plan.NoChanges",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdatePlanNoChanges::RunTest(const FString& Parameters)
{
	using namespace HotUpdatePlanTests;
	FRun Run(*this);
	const auto In = Unchanged();
	const auto Plan = Run.Preview(In);
	TestTrue(TEXT("Same five inputs: NoChanges, no new container or registry"),
		Plan.Status == EStatus::NoChanges && Plan.Diff.Status == EHotUpdateDiffStatus::NoChanges && Has(Plan, TEXT("NoChanges"))
		&& Keys(Plan.Diff.Unchanged) == TArray<FString>({ Body, Hero, Icon, Map, File })
		&& Plan.Diff.Added.IsEmpty() && Plan.Diff.Modified.IsEmpty() && Plan.Diff.Deleted.IsEmpty()
		&& Plan.CookMode == ECook::None && !Plan.bCompile && Plan.PackagesToPack.IsEmpty() && Plan.FilesToPack.IsEmpty()
		&& !FPaths::FileExists(Run.Project.Paths.GetBuildRootDir() / TEXT("VersionRegistry.json")));
	TestTrue(TEXT("Even an explicit attempt never dispatches an empty package"),
		Run.Observe([&] { return Run.Invoke(In, EGoal::Build); }).Status == EStatus::NoChanges);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdatePlanDeleteOnly, "HotUpdate.Core.Plan.DeleteOnly",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdatePlanDeleteOnly::RunTest(const FString& Parameters)
{
	using namespace HotUpdatePlanTests;
	FRun Run(*this);
	const auto In = WithoutTuning(Unchanged());
	const auto Plan = Run.Preview(In);
	TestTrue(TEXT("Confirmed tuning removal cannot become NoChanges"),
		DeletionBlocked(Plan) && Plan.Diff.Added.IsEmpty() && Plan.Diff.Modified.IsEmpty()
		&& Keys(Plan.Diff.Unchanged) == TArray<FString>({ Body, Hero, Icon, Map }));
	TestTrue(TEXT("Same empty pack set, but an explicit attempt stays blocked"),
		DeletionBlocked(Run.Observe([&] { return Run.Invoke(In, EGoal::Build); })));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdatePlanMixedDelete, "HotUpdate.Core.Plan.MixedDelete",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdatePlanMixedDelete::RunTest(const FString& Parameters)
{
	using namespace HotUpdatePlanTests;
	FRun Run(*this);
	const auto Mixed = Run.Preview(WithoutTuning(Sample()));
	TestTrue(TEXT("Block mixed changes but preserve both visible deltas"),
		DeletionBlocked(Mixed) && Keys(Mixed.Diff.Added) == TArray<FString>({ Icon })
		&& Keys(Mixed.Diff.Modified) == TArray<FString>({ Hero }) && !Has(Mixed, TEXT("PossibleRename")));
	auto In = Unchanged();
	const FString Renamed = TEXT("/Game/Test/renamed.json");
	auto* Entry = In.Current.Entries.FindByPredicate([](const auto& E) { return E.Key == File; });
	if (!TestTrue(TEXT("Rename source present"), Entry != nullptr)) return false;
	Entry->Key = Renamed;
	const auto Move = Run.Preview(WithoutTuning(MoveTemp(In)));
	TestTrue(TEXT("Rename preserves old and new keys and offers no redirect guarantee"),
		DeletionBlocked(Move) && Keys(Move.Diff.Added) == TArray<FString>({ Renamed }) && Move.Diff.Modified.IsEmpty()
		&& Move.Diff.Added[0].NewHash == Move.Diff.Deleted[0].OldHash
		&& Move.Diagnostics.ContainsByPredicate([&](const auto& D)
			{ return D.Code == TEXT("PossibleRename") && D.ResourceKey == File && D.Message.Contains(Renamed); }));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdatePlanScopeOrReadFailure, "HotUpdate.Core.Plan.ScopeOrReadFailure",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdatePlanScopeOrReadFailure::RunTest(const FString& Parameters)
{
	using namespace HotUpdatePlanTests;
	FRun Run(*this);
	auto Excluded = Unchanged();
	Excluded.Current.Entries.RemoveAll([](const auto& E) { return E.Key == Body; });
	Excluded.Current.Exclusions.Add({ Body, EHotUpdateInputExclusion::NeverCook, Body });
	RebuildGraph(Excluded);
	const auto Scope = Run.Preview(Excluded);
	TestTrue(TEXT("Excluded hard dependency: history-only absence, not deletion"),
		Scope.Status == EStatus::Blocked && Has(Scope, TEXT("ScopeChanged"), Body)
		&& Keys(Scope.Diff.OutOfScope) == TArray<FString>({ Body }) && Scope.Diff.OutOfScope[0].Detail == Body
		&& Scope.Diff.Deleted.IsEmpty() && Scope.Diff.Unknown.IsEmpty() && !Has(Scope, TEXT("DeletionUnsupported")));

	const auto Unknown = [&](const TCHAR* Label, const FPlan& Plan)
	{
		TestTrue(Label, Plan.Status == EStatus::Blocked && Has(Plan, TEXT("IncompleteScan"), File)
			&& Keys(Plan.Diff.Unknown) == TArray<FString>({ File }) && Plan.Diff.Deleted.IsEmpty()
			&& Plan.Diff.OutOfScope.IsEmpty() && !Has(Plan, TEXT("NoChanges")) && !Has(Plan, TEXT("DeletionUnsupported")));
	};
	auto Truncated = WithoutTuning(Unchanged());
	Truncated.Current.Status = EHotUpdateInputStatus::Incomplete;
	RebuildGraph(Truncated);
	Unknown(TEXT("Incomplete scan takes precedence over earlier removal evidence"), Run.Preview(Truncated));

	auto& Project = Run.Project;
	if (!TestTrue(TEXT("Prepare readable UFS source"), Project.Prepare())) return false;
	const auto Locked = Run.Preview([&]
	{
#if PLATFORM_WINDOWS
		// 追加模式不截断；Windows 禁止其他读取句柄。离开采集范围立即释放，再核对磁盘摘要。
		TUniquePtr<IFileHandle> Lock(IPlatformFile::GetPlatformPhysical().OpenWrite(*Project.Tuning, true, false));
		TestTrue(TEXT("Acquired exclusive Windows writer"), Lock.IsValid());
		return Project.Collect();
#else
		// POSIX 共享锁不一定阻止读。只替换实际文件的读取边界，保留挂载、stat 和失败归类。
		struct FDeniedRead final : HotUpdateSnapshot::FSourceFileReader
		{
			virtual FString Hash(const FString&, const FHotUpdateSnapshotControl&) override { return {}; }
		} Reader;
		return Project.Collect(Reader);
#endif
	});
	Unknown(TEXT("Unreadable file is not a removal"), Locked);
	TestTrue(TEXT("Real scanner reported the affected key"),
		Has(Locked, TEXT("FileHashFailed"), File) || Has(Locked, TEXT("FileStatFailed"), File));
	const auto Recovered = Run.Preview([&] { return Project.Collect(); });
	TestTrue(TEXT("Same bytes after release are readable again"),
		Recovered.Status == EStatus::Ready && Keys(Recovered.Diff.Modified) == TArray<FString>({ File }));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdatePlanFormatMismatch, "HotUpdate.Core.Plan.FormatMismatch",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdatePlanFormatMismatch::RunTest(const FString& Parameters)
{
	using namespace HotUpdatePlanTests;
	FRun Run(*this);
	const auto RequestPak = [&](FInputs In)
	{
		In.Request.Container.Mode = In.Baseline.Identity.RequestedMode = In.Current.AssetFormat = EMode::Pak;
		return Run.Preview(In);
	};
	const auto Assets = RequestPak(Sample());
	TestTrue(TEXT("IoStore root cannot accept the new UE package in a Pak"),
		Assets.Status == EStatus::Blocked && Keys(Assets.Diff.Added) == TArray<FString>({ Icon })
		&& Assets.Identity.AssetFormat == EMode::IoStore && Assets.Identity.RequestedMode == EMode::Pak
		&& Assets.Diagnostics.ContainsByPredicate([](const auto& D)
			{ return D.Code == TEXT("AssetFormatMismatch") && D.Severity == EHotUpdateDiagnosticSeverity::Error
				&& D.ResourceKey == TEXT("version.assetFormat") && D.Message.Contains(TEXT("IoStore")) && D.Message.Contains(TEXT("Pak")); }));
	const auto External = RequestPak(Sample(1, 2));
	TestTrue(TEXT("The same format pair permits UFS-only Pak without changing the asset chain"),
		External.Status == EStatus::Ready && External.Identity.AssetFormat == EMode::IoStore && External.EffectiveMode == EMode::Pak
		&& External.CookMode == ECook::None && External.PackagesToPack.IsEmpty() && External.FilesToPack == TArray<FString>({ File }));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdatePlanPreviewReadOnly, "HotUpdate.Core.Plan.PreviewReadOnly",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdatePlanPreviewReadOnly::RunTest(const FString& Parameters)
{
	using namespace HotUpdatePlanTests;
	FRun Run(*this);
	auto& Project = Run.Project;
	if (!TestTrue(TEXT("Seed isolated K3 project and legacy registry"), Project.Prepare() && Project.SeedProtectedFiles())) return false;
	const auto Read = [&]
	{
		auto In = Project.Collect();
		TestTrue(TEXT("Resolved moved custom baseline solely through legacy table"),
			In.Baseline.bSuccess && In.Baseline.FileManifestPath == Project.Moved && !In.Baseline.Source.FileManifestHash.IsEmpty());
		return In;
	};
	const auto First = Run.Preview(Read);
	const auto Second = Run.Preview(Read);
	TestTrue(TEXT("Repeated on-disk preview is stable; neither registry migration nor new version"),
		First.Status == EStatus::Ready && Second.Status == EStatus::Ready && First.FilesToPack == TArray<FString>({ File })
		&& !First.PlanDigest.IsEmpty() && First.PlanDigest == Second.PlanDigest && First.InputDigest == Second.InputDigest
		&& FPaths::FileExists(Project.LegacyTable) && !FPaths::FileExists(Project.Original)
		&& !FPaths::FileExists(Project.Paths.GetBuildRootDir() / TEXT("VersionRegistry.json"))
		&& !FPaths::FileExists(Project.Paths.GetVersionsRootDir() / TEXT("VersionRegistry.json")));
	const auto Assets = Run.Preview(Sample());
	TestTrue(TEXT("Compile and Cook are decisions only, including with populated caches"),
		Assets.Status == EStatus::Ready && Assets.bCompile && Assets.CookMode == ECook::Incremental);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdatePlanStale, "HotUpdate.Core.Plan.Stale",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdatePlanStale::RunTest(const FString& Parameters)
{
	using namespace HotUpdatePlanTests;
	using ECheckpoint = EHotUpdatePatchCheckpoint;
	FRun Run(*this);
	auto& Project = Run.Project;
	if (!TestTrue(TEXT("Prepare on-disk inputs"), Project.Prepare())) return false;
	const auto Preview = Run.Preview([&] { return Project.Collect(); });
	if (!TestTrue(TEXT("Usable original preview"), Preview.Status == EStatus::Ready
		&& Preview.FilesToPack == TArray<FString>({ File }) && !Preview.PlanDigest.IsEmpty())) return false;

	const auto Review = [&](const FString& ChangedKey)
	{
		for (const auto Gate : { ECheckpoint::BeforeBuild, ECheckpoint::BeforeCommit })
		{
			int32 Scans = 0, Inspections = 0;
			TUniquePtr<FHotUpdateBuildContext> Attempt;
			const auto Read = [&](FInputs& In)
			{
				++Scans;
				In = Project.Collect();
				Attempt = MakeUnique<FHotUpdateBuildContext>(MakeShared<FHotUpdateBuildRequest>(In.Request), Run.Effects);
				Attempt->ResolvedPaths.VersionDirectory = Project.Paths.GetVersionDir(In.Request.TargetVersion, In.Request.Platform);
				return In.Baseline.bSuccess && In.Current.IsComplete();
			};
			const auto Inspect = [&](const FInputs&, const FPlan&)
			{
				++Inspections;
				FHotUpdatePatchChecks Checks;
				Checks.bOutputVerified = Attempt && !FPaths::DirectoryExists(Attempt->ResolvedPaths.VersionDirectory);
				return Checks;
			};
			const auto Fresh = Run.Observe([&]
			{
				auto Result = HotUpdatePlanning::RevalidatePatch(Preview, Read, Inspect, Gate);
				// 变更后模拟继续执行：只能交给替身本次复核结果。列宽对照仅复核，不执行。
				if (Attempt && !ChangedKey.IsEmpty())
				{
					Attempt->Plan = MakeShared<FPlan>(Result);
					Run.Effects->Execute(*Attempt);
				}
				return Result;
			});
			TestEqual(TEXT("Fresh enumeration at each gate"), Scans, 1);
			if (ChangedKey.IsEmpty())
			{
				TestTrue(TEXT("Column width is not a build input"),
					Fresh.Status == EStatus::Ready && Fresh.InputDigest == Preview.InputDigest
					&& Fresh.PlanDigest == Preview.PlanDigest && Inspections == 1);
			}
			else
			{
				TestTrue(*ChangedKey, Fresh.Status == EStatus::PlanStale && Has(Fresh, TEXT("PlanStale"), ChangedKey)
					&& !Fresh.InputDigest.IsEmpty() && Fresh.InputDigest != Preview.InputDigest
					&& Fresh.PlanDigest != Preview.PlanDigest && Inspections == 0);
			}
		}
	};
	if (!TestTrue(TEXT("Change only the user column width"),
		Project.Save(Project.UserIni, TEXT("[HotUpdate.LastUsed.Diff]\nColumnWidth=240\n")))) return false;
	Review({});
	if (!TestTrue(TEXT("Same-length source edit"), Project.Save(Project.Tuning, TEXT(R"({"speed":150})")))) return false;
	Review(File);
	if (!TestTrue(TEXT("Restore source"), Project.Save(Project.Tuning, Project.CurrentText))) return false;
	const auto Current = Project.Collect().Current;
	if (!TestTrue(TEXT("Replace baseline with another valid record"),
		Current.Entries.Num() == 1 && Project.Save(Project.Moved, FProject::Manifest(Current.Entries[0])))) return false;
	Review(TEXT("Baseline"));
	if (!TestTrue(TEXT("Restore baseline"), Project.Save(Project.Moved, Project.BaseText))) return false;
	Project.Rules.NeverCookDirectories.Add(TEXT("/Game/Other"));
	Review(TEXT("Scope"));
	Project.Rules.NeverCookDirectories.Reset();
	if (!TestTrue(TEXT("Introduce previously unlisted source"), Project.Save(Project.Content / TEXT("Test/new.json"), TEXT("{}")))) return false;
	Review(TEXT("/Game/Test/new.json"));
	return true;
}

#endif
