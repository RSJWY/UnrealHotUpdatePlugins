// Copyright czm. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS

#include "HotUpdateDiffTool.h"
#include "HotUpdateUtils.h"
#include "HAL/FileManager.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "Misc/Guid.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateLegacyDiffTest, "HotUpdate.Editor.Diff.LegacyProjection",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateLegacyDiffTest::RunTest(const FString& Parameters)
{
	// 旧 Builder 按 BaseHashes ∪ CurrentPaths 枚举，按 CurrentHashes 判存在；两个输出都是追加。
	const TMap<FString, FString> Base = { { TEXT("Z"), TEXT("before") }, { TEXT("gone"), TEXT("g") },
		{ TEXT("same"), TEXT("S") } };
	const TMap<FString, FString> Current = { { TEXT("Z"), TEXT("after") }, { TEXT("same"), TEXT("s") },
		{ TEXT("A"), TEXT("new") }, { TEXT("not-selected"), TEXT("x") } };
	TArray<FString> Changed = { TEXT("existing") };
	FHotUpdateDiffReport Report;
	Report.BaseVersion = TEXT("keep");
	Report.UnchangedAssets.AddDefaulted_GetRef().AssetPath = TEXT("existing");
	HotUpdateUtils::CalculateAssetDiff({ TEXT("A"), TEXT("A"), TEXT("no-hash") }, Current,
		{ { TEXT("Z"), 5 } }, Base, { { TEXT("Z"), 8 }, { TEXT("gone"), 4 } }, Changed, Report);
	TestTrue(TEXT("Append in old order, without unselected/absent hashes or deletions"),
		Changed == TArray<FString>({ TEXT("existing"), TEXT("Z"), TEXT("A") })
		&& Report.BaseVersion == TEXT("keep") && Report.GetTotalChangedCount() == 3
		&& Report.GetTotalSizeDifference() == -7);
	TestTrue(TEXT("Four old categories, zero fallback sizes and original byte descriptions"),
		Report.AddedAssets.Num() == 1 && Report.AddedAssets[0].AssetPath == TEXT("A")
		&& Report.AddedAssets[0].NewSize == 0 && Report.AddedAssets[0].NewHash == TEXT("new")
		&& Report.ModifiedAssets.Num() == 1 && Report.ModifiedAssets[0].AssetPath == TEXT("Z")
		&& Report.ModifiedAssets[0].ChangeDescription == TEXT("修改资源 (大小变化: -3 bytes)")
		&& Report.DeletedAssets.Num() == 1 && Report.DeletedAssets[0].AssetPath == TEXT("gone")
		&& Report.UnchangedAssets.Num() == 2 && Report.UnchangedAssets[0].AssetPath == TEXT("existing")
		&& Report.UnchangedAssets[1].AssetPath == TEXT("same") && Report.UnchangedAssets[1].ChangeDescription.IsEmpty());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateHistoryDiffTest, "HotUpdate.Editor.Diff.UnversionedHistory",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateHistoryDiffTest::RunTest(const FString& Parameters)
{
	const FString Dir = FPaths::AutomationTransientDir() / FGuid::NewGuid().ToString(EGuidFormats::Digits);
	IFileManager& Files = IFileManager::Get();
	if (!TestTrue(TEXT("New fixture directory"), !Files.DirectoryExists(*Dir) && Files.MakeDirectory(*Dir, true)))
	{
		return false;
	}
	const FString A = Dir / TEXT("9.9.9.json");
	const FString B = Dir / TEXT("8.8.8.json");
	ON_SCOPE_EXIT
	{
		Files.Delete(*A);
		Files.Delete(*B);
		Files.DeleteDirectory(*Dir);
	};
	const FString Old = TEXT(R"({"assets":[{"path":"/Game/A","size":4,"hash":"a"}]})");
	const FString New = TEXT(R"({"files":[{"filePath":"/Game/B","fileSize":4,"fileHash":"a"}]})");
	if (!TestTrue(TEXT("Two compare-only manifests"), FFileHelper::SaveStringToFile(Old, *A)
		&& FFileHelper::SaveStringToFile(New, *B)))
	{
		return false;
	}
	const auto Report = FHotUpdateDiffTool().CompareManifests(A, B);
	TestTrue(TEXT("No filename or path as version"), !Report.BaseVersion.Contains(TEXT("9.9.9"))
		&& !Report.TargetVersion.Contains(TEXT("8.8.8")) && Report.BaseVersion != Report.TargetVersion);
	TestTrue(TEXT("Historical absence still visible and exportable"), Report.GetTotalChangedCount() == 2
		&& Report.AddedAssets.Num() == 1 && Report.AddedAssets[0].AssetPath == TEXT("/Game/B")
		&& Report.DeletedAssets.Num() == 1 && Report.DeletedAssets[0].AssetPath == TEXT("/Game/A")
		&& Report.GetTotalSizeDifference() == 0);
	return true;
}

#endif
