// Copyright czm. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS

#include "Adapters/HotUpdateProjectInputAdapter.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "Async/Async.h"
#include "HAL/FileManager.h"
#include "HotUpdateAssetFilter.h"
#include "HotUpdatePackageHelper.h"
#include "HotUpdatePackagingSettingsHelper.h"
#include "Misc/AssetRegistryInterface.h"
#include "Misc/AutomationTest.h"
#include "Misc/Guid.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "Settings/ProjectPackagingSettings.h"
#include "UObject/CoreRedirects.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectGlobals.h"

namespace HotUpdateProjectInputTests
{
	static bool Complete(FAutomationTestBase& Test, const FHotUpdateProjectInputs& Result)
	{
		for (const auto& Diagnostic : Result.Diagnostics)
		{
			Test.AddError(FString::Printf(TEXT("%s: %s %s"), *Diagnostic.Code.ToString(),
				*Diagnostic.ResourceKey, *Diagnostic.Message));
		}
		return Test.TestTrue(TEXT("Input collection complete"), Result.IsComplete());
	}

	// 用旧的两次过滤查询分别验证生产桥接中的属性拆分，避免硬软互换但总集合不变。
	static bool SameDirectEdges(IAssetRegistry& Registry, const FString& Name, UE::AssetRegistry::EDependencyQuery Query,
		const TArray<FString>& Actual)
	{
		TArray<FName> Expected;
		if (!Registry.GetDependencies(FName(*Name), Expected, UE::AssetRegistry::EDependencyCategory::Package,
			UE::AssetRegistry::FDependencyQuery(Query)) || Actual.Num() != Expected.Num())
		{
			return false;
		}
		TSet<FString> Remaining(Actual);
		for (const FName& Target : Expected)
		{
			if (!Remaining.Remove(Target.ToString()))
			{
				return false;
			}
		}
		return Remaining.IsEmpty();
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateProjectDefaultTest, "HotUpdate.Core.Snapshot.Input.Project.LegacyScope",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateProjectDefaultTest::RunTest(const FString& Parameters)
{
	const auto Result = FHotUpdateProjectInputAdapter::Collect(FHotUpdateBuildRequest{});
	if (!HotUpdateProjectInputTests::Complete(*this, Result))
	{
		return false;
	}
	// 直接使用旧解析器的公开分步方法，避免调用其无超时的同步等待循环。
	IAssetRegistry* Registry = IAssetRegistry::Get();
	UProjectPackagingSettings* Settings = FHotUpdatePackagingSettingsHelper::GetPackagingSettings();
	if (!TestNotNull(TEXT("Registry"), Registry) || !TestNotNull(TEXT("Settings"), Settings))
	{
		return false;
	}
	auto Direct = FHotUpdatePackagingSettingsHelper::CollectMapsToCook(Settings);
	TestTrue(TEXT("Default project rules do not implicitly add whitelist directories"),
		Result.Rules.Assets == EHotUpdateInputSource::Uncollected && Result.Rules.NonAssets == EHotUpdateInputSource::Uncollected
		&& Result.Rules.bIncludeDependencies && Result.Rules.bSkipEditorContent == bool(Settings->bSkipEditorContent)
		&& Result.Rules.AdditionalDirectories.IsEmpty());
	for (const FString& Map : Direct)
	{
		TestTrue(*Map, Result.Rules.MapsToCook.Contains(Map));
	}
	for (const auto& Dir : Settings->DirectoriesToAlwaysCook)
	{
		if (!Dir.Path.IsEmpty())
		{
			FString Rule = FHotUpdatePackageHelper::NormalizeAssetPath(Dir.Path);
			FPaths::NormalizeDirectoryName(Rule);
			TestTrue(*Rule, Result.Rules.AlwaysCookDirectories.Contains(Rule));
		}
	}
	Direct.Append(FHotUpdatePackagingSettingsHelper::CollectAlwaysCookAssets(Settings, Registry));
	Direct.RemoveAll([Settings](const FString& Name) { return FHotUpdatePackagingSettingsHelper::ShouldExcludeAsset(Name, Settings); });
	if (Settings->bSkipEditorContent)
	{
		FHotUpdatePackagingSettingsHelper::FilterEditorContent(Direct);
	}
	const TSet<FString> Roots(Direct);
	TSet<FString> Expected(Roots);
	for (const FString& Root : Roots)
	{
		FHotUpdateAssetFilter::GetDependencies(Root, Registry, EHotUpdateDependencyStrategy::IncludeAll, Expected);
	}
	for (auto It = Expected.CreateIterator(); It; ++It)
	{
		if (!Roots.Contains(*It) && FHotUpdatePackageHelper::IsExternalAsset(*It))
		{
			It.RemoveCurrent();
		}
	}

	TestEqual(TEXT("All packages, including engine and plugin content"), Result.Packages.Num(), Expected.Num());
	int32 RootCount = 0;
	for (const auto& Package : Result.Packages)
	{
		RootCount += Package.IsRoot() ? 1 : 0;
		TestTrue(*Package.PackageName, Expected.Remove(Package.PackageName) == 1
			&& Package.IsRoot() == Roots.Contains(Package.PackageName) && Package.bDependenciesComplete
			&& !FPaths::IsRelative(Package.LocalSourcePath) && FPaths::FileExists(Package.LocalSourcePath));
		if (!Package.ClassPath.IsEmpty())
		{
			TestEqual(TEXT("Resolved class: ") + Package.PackageName, Package.ClassPath,
				FCoreRedirects::GetRedirectedName(ECoreRedirectFlags::Type_Class,
					FCoreRedirectObjectName(Package.ClassPath)).ToString());
		}
		TestTrue(TEXT("Hard: ") + Package.PackageName, HotUpdateProjectInputTests::SameDirectEdges(*Registry,
			Package.PackageName, UE::AssetRegistry::EDependencyQuery::Hard, Package.HardDependencies));
		TestTrue(TEXT("Soft: ") + Package.PackageName, HotUpdateProjectInputTests::SameDirectEdges(*Registry,
			Package.PackageName, UE::AssetRegistry::EDependencyQuery::Soft, Package.SoftDependencies));
	}
	for (const FString& Missing : Expected)
	{
		AddError(TEXT("Missing legacy input: ") + Missing);
	}
	TestEqual(TEXT("Distinct direct roots"), RootCount, Roots.Num());
	// 旧 UFS 步骤是私有的。独立枚举其配置目录，按原侧车过滤口径逐路径核对。
	TSet<FString> ExpectedFiles;
	for (const auto& Dir : Settings->DirectoriesToAlwaysStageAsUFS)
	{
		if (Dir.Path.IsEmpty())
		{
			continue;
		}
		FString Rule = FString(TEXT("/Game")) / Dir.Path;
		FPaths::NormalizeDirectoryName(Rule);
		TestTrue(*Rule, Result.Rules.StageAsUFSDirectories.Contains(Rule));
		TArray<FString> Files;
		IFileManager::Get().FindFilesRecursive(Files, *(FPaths::ProjectContentDir() / Dir.Path), TEXT("*"), true, false);
		for (const FString& File : Files)
		{
			const FString Ext = FPaths::GetExtension(File);
			if (!FHotUpdatePackageHelper::IsUAssetExtension(Ext) && Ext != TEXT("uexp") && Ext != TEXT("ubulk") && Ext != TEXT("uptnl"))
			{
				ExpectedFiles.Add(FPaths::ConvertRelativePathToFull(File));
			}
		}
	}
	TestEqual(TEXT("Staged file count"), Result.UFSFiles.Num(), ExpectedFiles.Num());
	for (const auto& File : Result.UFSFiles)
	{
		TestTrue(*File.LocalSourcePath, ExpectedFiles.Remove(File.LocalSourcePath) == 1
			&& !File.RootReasons.IsEmpty() && File.RootReasons[0].Origin == EHotUpdateInputOrigin::StageAsUFS);
	}
	TestTrue(TEXT("All staged files accounted for"), ExpectedFiles.IsEmpty());
	AddInfo(FString::Printf(TEXT("Legacy comparison: roots=%d dependencies=%d UFS=%d"),
		RootCount, Result.Packages.Num() - RootCount, Result.UFSFiles.Num()));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateProjectCustomTest, "HotUpdate.Core.Snapshot.Input.Project.PluginAndCustom",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateProjectCustomTest::RunTest(const FString& Parameters)
{
	using EOrigin = EHotUpdateInputOrigin;
	using ESource = EHotUpdateInputSource;
	const FString Map = TEXT("/HotUpdatePlugin/Maps/Start");
	const FString Directory = TEXT("/HotUpdatePlugin/Maps");
	FString Filename;
	if (!TestTrue(TEXT("Plugin's own startup map is mounted"), FPackageName::DoesPackageExist(Map, &Filename)))
	{
		return false;
	}
	FHotUpdateBuildRequest Custom;
	Custom.Kind = EHotUpdateBuildKind::Custom;
	Custom.Assets = { ESource::Explicit, { FPaths::ConvertRelativePathToFull(Filename) } };
	Custom.NonAssets.Source = ESource::Explicit;
	const auto Before = Custom;
	const auto Selected = FHotUpdateProjectInputAdapter::Collect(Custom);
	if (!HotUpdateProjectInputTests::Complete(*this, Selected) || !TestEqual(TEXT("Only the selected map"), Selected.Packages.Num(), 1))
	{
		return false;
	}
	const auto& Root = Selected.Packages[0];
	TestTrue(TEXT("Frozen request, mount and explicit selection"), Custom == Before && Selected.UFSFiles.IsEmpty()
		&& Selected.Mounts.Contains(TEXT("/HotUpdatePlugin/")) && Selected.Mounts.Contains(TEXT("/Game/"))
		&& Root.PackageName == Map && Root.IsRoot() && Root.RootReasons[0].Origin == EOrigin::Explicit
		&& FPaths::IsSamePath(Root.LocalSourcePath, Filename) && Root.ClassPath == TEXT("/Script/Engine.World")
		&& Root.bDependenciesComplete);
	TestTrue(TEXT("Hand selection does not put machine paths into rules"), Selected.Rules.Assets == ESource::Explicit
		&& Selected.Rules.NonAssets == ESource::Explicit && Selected.Rules.MapsToCook.IsEmpty()
		&& Selected.Rules.AlwaysCookDirectories.IsEmpty() && Selected.Rules.StageAsUFSDirectories.IsEmpty()
		&& !Selected.Rules.bIncludeDependencies && Root.IsRoot() && Root.RootReasons[0].Rule.IsEmpty());

	FHotUpdateBuildRequest Request;
	Request.Assets.Source = ESource::Collected;
	Request.NonAssets.Source = ESource::Explicit;
	TestTrue(TEXT("Collected and explicit empty lists do not fall back to defaults"),
		FHotUpdateProjectInputAdapter::Collect(Request).Status == EHotUpdateInputStatus::Empty);
	Request.Assets = { ESource::Collected, { Map } };
	const auto Precollected = FHotUpdateProjectInputAdapter::Collect(Request);
	TestTrue(TEXT("Precollected is not re-expanded"), Precollected.IsComplete() && Precollected.Packages.Num() == 1
		&& Precollected.Rules.Assets == ESource::Collected && Precollected.Packages[0].IsRoot()
		&& Precollected.Packages[0].RootReasons[0].Origin == EOrigin::Collected);

	const auto Extended = FHotUpdateProjectInputAdapter::Collect(FHotUpdateBuildRequest{}, { Directory });
	if (!HotUpdateProjectInputTests::Complete(*this, Extended))
	{
		return false;
	}
	TestTrue(TEXT("Opt-in directory is a separate reason even when the map is already selected"),
		Extended.Rules.AdditionalDirectories == TArray<FString>{ Directory }
		&& Extended.Packages.ContainsByPredicate([&](const FHotUpdateInputPackage& Package)
		{
			return Package.PackageName == Map && Package.RootReasons.Contains(FHotUpdateInputReason{ EOrigin::AdditionalDirectory, Directory });
		}));
	Custom.Assets.Paths.Reset();
	if (!Extended.UFSFiles.IsEmpty())
	{
		Custom.NonAssets.Paths = { Extended.UFSFiles[0].LocalSourcePath };
		const auto Files = FHotUpdateProjectInputAdapter::Collect(Custom);
		TestTrue(TEXT("Only the hand-selected UFS file"), Files.Status == EHotUpdateInputStatus::UFSOnly
			&& Files.Packages.IsEmpty() && Files.UFSFiles.Num() == 1 && Files.UFSFiles[0].LocalSourcePath == Custom.NonAssets.Paths[0]
			&& !Files.UFSFiles[0].RootReasons.IsEmpty() && Files.UFSFiles[0].RootReasons[0].Origin == EOrigin::Explicit);
	}
	Custom.NonAssets.Paths = { FPaths::ProjectContentDir() / FGuid::NewGuid().ToString() + TEXT(".json") };
	TestFalse(TEXT("Missing manual file is not a successful empty selection"), FHotUpdateProjectInputAdapter::Collect(Custom).IsComplete());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateProjectSafetyTest, "HotUpdate.Core.Snapshot.Input.Project.DirtyAndThread",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateProjectSafetyTest::RunTest(const FString& Parameters)
{
	const auto Worker = Async(EAsyncExecution::Thread, [] { return FHotUpdateProjectInputAdapter::Collect(FHotUpdateBuildRequest{}); }).Get();
	TestTrue(TEXT("No project access from a worker"), Worker.Status == EHotUpdateInputStatus::WrongThread && !Worker.IsComplete());

	const FString Name = TEXT("/Game/HotUpdateInputTest_") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	const TStrongObjectPtr<UPackage> Dirty(CreatePackage(*Name));
	if (!TestNotNull(TEXT("Unique unsaved package"), Dirty.Get()))
	{
		return false;
	}
	ON_SCOPE_EXIT { Dirty->SetDirtyFlag(false); };
	Dirty->SetDirtyFlag(true);
	FHotUpdateBuildRequest Request;
	Request.Assets = { EHotUpdateInputSource::Explicit, { Name } };
	Request.NonAssets.Source = EHotUpdateInputSource::Explicit;
	const auto Result = FHotUpdateProjectInputAdapter::Collect(Request);
	TestTrue(TEXT("Save required for this exact package"), !Result.IsComplete()
		&& Result.Diagnostics.ContainsByPredicate([&](const FHotUpdateDiagnostic& Error)
		{
			return Error.Code == TEXT("DirtyPackage") && Error.ResourceKey == Name && !Error.Remedy.IsEmpty();
		}));
	TestTrue(TEXT("Preview never saves or clears dirty flag"), Dirty->IsDirty() && !FPackageName::DoesPackageExist(Name));
	return true;
}

#endif
