// Copyright czm. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS

#include "Adapters/HotUpdateBuildAdapter.h"
#include "Misc/AutomationTest.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateResultAdapterTest, "HotUpdate.Core.Config.Results",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateResultAdapterTest::RunTest(const FString& Parameters)
{
	using namespace HotUpdateBuildAdapter;
	FHotUpdateBuildOutcome Outcome;
	Outcome.Kind = EHotUpdateBuildKind::Base;
	Outcome.Status = EHotUpdateBuildStatus::Succeeded;
	Outcome.TargetVersion = TEXT("1.0.0");
	Outcome.Platform = EHotUpdateBuildPlatform::Android;
	auto& Files = Outcome.Artifacts;
	Files.OutputDirectory = TEXT("Archive");
	Files.ExecutablePath = TEXT("Archive/Game.apk");
	Files.FileManifestPath = TEXT("Versions/filemanifest.json");
	const auto Base = ToBaseResult(Outcome);
	TestTrue(TEXT("Separate archive and source baseline"), Base.bSuccess && !Base.bNoChanges && Base.ErrorMessage.IsEmpty()
		&& Base.Platform == EHotUpdatePlatform::Android && Base.VersionString == Outcome.TargetVersion
		&& Base.ExecutablePath == Files.ExecutablePath && Base.OutputDirectory == Files.OutputDirectory
		&& Base.ResourceHashPath == Files.FileManifestPath);

	Outcome.Kind = EHotUpdateBuildKind::Patch;
	Outcome.TargetVersion = TEXT("1.0.2");
	Outcome.ParentVersion = TEXT("1.0.1");
	Outcome.RootBaseVersion = TEXT("1.0.0");
	Files.OutputDirectory = TEXT("Versions/1.0.2");
	Files.PrimaryContainerPath = TEXT("MyPatch.utoc");
	Files.DataContainerPath = TEXT("MyPatch.ucas");
	Files.ManifestPath = TEXT("Versions/1.0.2/manifest.json");
	Files.ContainerSize = int64(5) << 30;
	Files.AssetCount = 2;
	Outcome.Diff.BaseVersion = Outcome.ParentVersion;
	Outcome.Diff.TargetVersion = Outcome.TargetVersion;
	Outcome.Diff.Added.Add({ TEXT("Icon"), 0, 10, {}, TEXT("i1"), TEXT("new") });
	Outcome.Diff.Modified.Add({ TEXT("Hero"), 3, 4, TEXT("h1"), TEXT("h2"), TEXT("modified") });
	Outcome.Diff.Deleted.Add({ TEXT("Old"), 1, 0, TEXT("old"), {}, TEXT("missing") });
	Outcome.Diff.Unchanged.Add({ TEXT("Body"), 8, 8, TEXT("b1"), TEXT("b1"), TEXT("same") });
	// 验证投影，不根据差异自行判断成功、失败或重算变更数。
	Outcome.Status = EHotUpdateBuildStatus::Blocked;
	const auto Blocked = ToPatchResult(Outcome);
	const auto& Report = Blocked.DiffReport;
	TestTrue(TEXT("Keep all four diff groups on a blocked result"), !Blocked.bSuccess && !Blocked.ErrorMessage.IsEmpty()
		&& Report.AddedAssets.Num() == 1 && Report.AddedAssets[0].ChangeType == EHotUpdateFileChangeType::Added
		&& Report.ModifiedAssets.Num() == 1 && Report.ModifiedAssets[0].ChangeType == EHotUpdateFileChangeType::Modified
		&& Report.DeletedAssets.Num() == 1 && Report.DeletedAssets[0].ChangeType == EHotUpdateFileChangeType::Deleted
		&& Report.UnchangedAssets.Num() == 1 && Report.UnchangedAssets[0].ChangeType == EHotUpdateFileChangeType::Unchanged);
	Outcome.Diff.Deleted.Reset();
	Outcome.Status = EHotUpdateBuildStatus::Succeeded;
	const auto Patch = ToPatchResult(Outcome);
	TestTrue(TEXT("Direct parent, not root base"), Patch.bSuccess && Patch.BaseVersion == TEXT("1.0.1")
		&& Patch.PatchVersion == TEXT("1.0.2") && Patch.DiffReport.BaseVersion == Patch.BaseVersion
		&& Patch.DiffReport.TargetVersion == Patch.PatchVersion && Patch.OutputDirectory == Files.OutputDirectory
		&& Patch.PatchUtocPath == Files.PrimaryContainerPath && Patch.PatchUcasPath == Files.DataContainerPath
		&& Patch.ManifestFilePath == Files.ManifestPath && Patch.ChangedAssetCount == 2 && Patch.PatchSize == Files.ContainerSize);
	if (!TestEqual(TEXT("One modification"), Patch.DiffReport.ModifiedAssets.Num(), 1)) return false;
	const auto& Hero = Patch.DiffReport.ModifiedAssets[0];
	TestTrue(TEXT("All per-key fields"), Hero.AssetPath == TEXT("Hero") && Hero.OldSize == 3 && Hero.NewSize == 4
		&& Hero.OldHash == TEXT("h1") && Hero.NewHash == TEXT("h2") && Hero.ChangeDescription == TEXT("modified"));

	Outcome.Kind = EHotUpdateBuildKind::Custom;
	Files.PrimaryContainerPath = TEXT("Bundle.pak");
	Files.DataContainerPath.Reset();
	const auto Custom = ToCustomResult(Outcome);
	TestTrue(TEXT("Legacy Pak path and 64-bit size"), Custom.bSuccess && !Custom.bNoChanges && Custom.PatchVersion == Outcome.TargetVersion
		&& Custom.OutputDirectory == Files.OutputDirectory && Custom.ManifestFilePath == Files.ManifestPath
		&& Custom.PatchUtocPath == Files.PrimaryContainerPath && Custom.PatchSize == Files.ContainerSize
		&& Custom.AssetCount == Files.AssetCount);
	TestFalse(TEXT("Wrong adapter fails closed"), ToPatchResult(Outcome).bSuccess);

	Outcome = {};
	Outcome.Kind = EHotUpdateBuildKind::Patch;
	Outcome.Status = EHotUpdateBuildStatus::NoChanges;
	const auto Empty = ToPatchResult(Outcome);
	TestTrue(TEXT("NoChanges is not a new package"), Empty.bSuccess && Empty.bNoChanges && !Empty.ErrorMessage.IsEmpty()
		&& Empty.PatchUtocPath.IsEmpty() && Empty.ManifestFilePath.IsEmpty());
	Outcome.Status = EHotUpdateBuildStatus::Cancelled;
	TestFalse(TEXT("Cancel is not success"), ToPatchResult(Outcome).bSuccess);
	Outcome.Status = EHotUpdateBuildStatus::Failed;
	Outcome.Diagnostics.Add({ TEXT("ReadFailed"), EHotUpdateDiagnosticSeverity::Error, TEXT("Read"), TEXT("Hero"), TEXT("first"), {} });
	Outcome.Diagnostics.Add({ TEXT("Done"), EHotUpdateDiagnosticSeverity::Info, TEXT("Finish"), {}, TEXT("last"), {} });
	const auto Failure = ToPatchResult(Outcome);
	TestTrue(TEXT("First blocking diagnostic"), !Failure.bSuccess && Failure.ErrorMessage == TEXT("first"));
	Outcome.Status = EHotUpdateBuildStatus::Succeeded;
	TestFalse(TEXT("Error wins over inconsistent success"), ToPatchResult(Outcome).bSuccess);
	Outcome.Status = EHotUpdateBuildStatus::NoChanges;
	Outcome.Kind = EHotUpdateBuildKind::Base;
	const auto BadBase = ToBaseResult(Outcome);
	Outcome.Kind = EHotUpdateBuildKind::Custom;
	const auto BadCustom = ToCustomResult(Outcome);
	TestTrue(TEXT("Errors cannot be masked by NoChanges"), !BadBase.bSuccess && !BadBase.bNoChanges
		&& !BadCustom.bSuccess && !BadCustom.bNoChanges);
	return !HasAnyErrors();
}

#endif // WITH_DEV_AUTOMATION_TESTS
