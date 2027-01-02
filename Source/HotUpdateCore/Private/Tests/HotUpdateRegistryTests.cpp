// Copyright czm. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS

#include "Version/HotUpdateRegistry.h"
#include "HAL/FileManager.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/ScopedTemporaryDirectory.h"
#include "Snapshot/SourceSnapshotJson.h"

namespace HotUpdateRegistryTests
{
	using namespace HotUpdateRegistry;
	using EPlatform = EHotUpdateBuildPlatform;
	using EKind = EHotUpdateBuildKind;
	using FTable = FHotUpdateRegistrySnapshot;
	using FCandidate = FHotUpdateRegistryCandidate;
	using FDiagnostics = TArray<FHotUpdateDiagnostic>;

	static FHotUpdateRegistryRecord Row(const FHotUpdateBuildPaths& Paths)
	{
		FHotUpdateRegistryRecord R;
		R.VersionString = TEXT("1.0.1");
		R.BaseVersion = TEXT("1.0.0");
		R.Kind = EKind::Patch;
		R.CreatedTime = FDateTime(2026, 11, 15, 9, 10, 11);
		const FString Dir = Paths.GetVersionDir(R.VersionString, R.Platform);
		R.FileManifestPath = Dir / TEXT("filemanifest.json");
		R.UtocPath = Dir / TEXT("Paks/Patch_1.0.1_P.pak");
		R.AssetCount = 357;
		R.PackageSize = 4294967298LL;
		return R;
	}

	static bool Write(const FString& Path, const FString& Value)
	{
		return IFileManager::Get().MakeDirectory(*FPaths::GetPath(Path), true)
			&& FFileHelper::SaveStringToFile(Value, *Path, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
	}

	static bool Has(const FDiagnostics& Diagnostics, FName Code)
	{
		return !Diagnostics.IsEmpty() && Diagnostics.Last().Code == Code;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateRegistryRoundTrip, "HotUpdate.Core.Registry.CandidateAndReadBack",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateRegistryRoundTrip::RunTest(const FString& Parameters)
{
	using namespace HotUpdateRegistryTests;
	UE::FScopedTemporaryDirectory Temp;
	if (!TestTrue(TEXT("Isolated root"), Temp.IsValid())) return false;
	const FHotUpdateBuildPaths Paths(Temp.GetPath() / TEXT("独立工程/Saved"));
	const FString Path = Paths.GetBuildRootDir() / TEXT("VersionRegistry.json");
	FDiagnostics D;
	FTable Empty, First, Second;
	FCandidate Candidate;
	auto Item = Row(Paths);
	if (!TestTrue(TEXT("Read absent, prepare in memory"), Read(Paths, Empty, D) && Empty.Records.IsEmpty()
		&& Prepare(Empty, Item, Candidate, D) && !FPaths::DirectoryExists(Paths.GetBuildRootDir()))) return false;
	TestTrue(TEXT("The actual file is read back"), Replace(Paths, Empty, Candidate, First, D)
		&& First.OriginalBytes == Candidate.Bytes && First.Digest == Candidate.Digest && D.IsEmpty());
	if (!TestEqual(TEXT("One Windows record"), First.Records.Num(), 1)) return false;
	const auto& Actual = First.Records[0];
	TestTrue(TEXT("Direct version, platform, instant, size and paths survive"),
		Actual.Platform == Item.Platform && Actual.VersionString == Item.VersionString && Actual.Kind == EKind::Patch
		&& Actual.BaseVersion == Item.BaseVersion && Actual.CreatedTime == Item.CreatedTime
		&& Actual.PackageSize == Item.PackageSize && Actual.AssetCount == Item.AssetCount
		&& Actual.FileManifestPath == Item.FileManifestPath && Actual.UtocPath == Item.UtocPath);
	auto Alias = Item;
	Alias.VersionString = TEXT("01.0.1.0");
	TestTrue(TEXT("Same numeric version on the same platform is a conflict"),
		!Prepare(First, Alias, Candidate, D) && Has(D, TEXT("TargetExists")));
	Item.Platform = EPlatform::Linux;
	Item.FileManifestPath = Paths.GetVersionDir(Item.VersionString, Item.Platform) / TEXT("filemanifest.json");
	Item.UtocPath = FPaths::GetPath(Item.FileManifestPath) / TEXT("Paks/Patch_1.0.1_P.pak");
	TestTrue(TEXT("Keep both platforms"), Prepare(First, Item, Candidate, D)
		&& Replace(Paths, First, Candidate, Second, D) && Second.Records.Num() == 2
		&& Second.Contains(Item.VersionString, EPlatform::Windows) && Second.Contains(Item.VersionString, EPlatform::Linux));
	Item.Kind = EKind::Custom;
	TestTrue(TEXT("Custom cannot register"), !Prepare(Second, Item, Candidate, D) && Has(D, TEXT("InvalidRegistryRecord")));
	TestFalse(TEXT("Absent platform does not remove other records"),
		PrepareMaintenance(Second, { Item.VersionString }, EPlatform::IOS, Candidate, D));
	TArray<FString> Files;
	IFileManager::Get().FindFiles(Files, *(Paths.GetBuildRootDir() / TEXT("*")), true, false);
	TestTrue(TEXT("No temporary alongside the committed table"), Files.Num() == 1 && FPaths::FileExists(Path));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateRegistryExternal, "HotUpdate.Core.Registry.RejectDamagedOrStale",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateRegistryExternal::RunTest(const FString& Parameters)
{
	using namespace HotUpdateRegistryTests;
	UE::FScopedTemporaryDirectory Temp;
	if (!TestTrue(TEXT("Isolated root"), Temp.IsValid())) return false;
	const FHotUpdateBuildPaths Paths(Temp.GetPath() / TEXT("Saved"));
	const FString Path = Paths.GetBuildRootDir() / TEXT("VersionRegistry.json");
	const FString Legacy = Paths.GetLegacyVersionRootDir() / TEXT("VersionRegistry.json");
	const FString Table = TEXT("{\"versions\":[]}");
	FDiagnostics D;
	FTable Original, Actual;
	FCandidate Candidate;
	TestTrue(TEXT("Prepare on an empty existing table"), Write(Path, Table) && Read(Paths, Original, D)
		&& Prepare(Original, Row(Paths), Candidate, D));
	const FString External = Table + TEXT("\n");
	TestTrue(TEXT("Even whitespace changed after preflight blocks replace"), Write(Path, External)
		&& !Replace(Paths, Original, Candidate, Actual, D) && Has(D, TEXT("RegistryChanged")));
	FString Raw;
	TestTrue(TEXT("External bytes preserved"), FFileHelper::LoadFileToString(Raw, *Path) && Raw == External);
	TestTrue(TEXT("Prepare on current input"), Read(Paths, Original, D) && Prepare(Original, Row(Paths), Candidate, D));
	Candidate.Bytes.Add(' ');
	TestTrue(TEXT("Candidate changed after readback"), !Replace(Paths, Original, Candidate, Actual, D)
		&& Has(D, TEXT("InvalidRegistry")) && Read(Paths, Actual, D) && Actual.Digest == Original.Digest);
	TestTrue(TEXT("Valid fallback exists"), Write(Legacy, Table));
	const FString RowText = TEXT(R"({"versionString":"1","packageKind":0,"platform":0,"baseVersion":""})");
	const TArray<FString> Invalid = {
		TEXT("{"), TEXT("{}"), TEXT("{\"versions\":[],\"versions\":[]}"),
		FString(TEXT("{\"versions\":[")) + RowText + TEXT(",") + RowText + TEXT("]}"),
		TEXT(R"({"versions":[{"versionString":"1","packageKind":0,"platform":99,"baseVersion":""}]})")
	};
	for (const auto& Text : Invalid)
	{
		TestTrue(TEXT("Do not overwrite or fall through a damaged table"), Write(Path, Text) && !Read(Paths, Actual, D)
			&& Has(D, TEXT("InvalidRegistry")) && FFileHelper::LoadFileToString(Raw, *Path) && Raw == Text);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateRegistryLegacy, "HotUpdate.Core.Registry.LegacyIsReadOnly",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateRegistryLegacy::RunTest(const FString& Parameters)
{
	using namespace HotUpdateRegistryTests;
	UE::FScopedTemporaryDirectory Temp;
	if (!TestTrue(TEXT("Isolated root"), Temp.IsValid())) return false;
	const FHotUpdateBuildPaths Paths(FPaths::ConvertRelativePathToFull(Temp.GetPath()) / TEXT("Saved"));
	const FString Path = Paths.GetBuildRootDir() / TEXT("VersionRegistry.json");
	const FString Legacy = Paths.GetLegacyVersionRootDir() / TEXT("VersionRegistry.json");
	const FString Previous = Paths.GetLegacyVersionRootDir() / TEXT("1.0.0/Windows/filemanifest.json");
	const FString Moved = Paths.GetVersionsRootDir() / TEXT("1.0.0/Windows/filemanifest.json");
	const FString Table = FString::Printf(TEXT(R"({"other":42,"versions":[{"versionString":"1.0.0","packageKind":0,"platform":0,"baseVersion":"","fileManifestPath":"%s","owner":"team"}]})"), *Previous);
	FTable Old, Actual;
	FCandidate Candidate;
	FDiagnostics D;
	if (!TestTrue(TEXT("Read-only lookup with in-memory path remapping"), Write(Legacy, Table) && Write(Moved, TEXT("{}"))
		&& Read(Paths, Old, D) && Old.bNeedsMigration && Old.Records.Num() == 1
		&& Old.Records[0].FileManifestPath == Moved && !FPaths::FileExists(Path))) return false;
	TestTrue(TEXT("Same original, candidate includes patch plus existing base"),
		Prepare(Old, Row(Paths), Candidate, D) && !FPaths::FileExists(Path)
		&& Replace(Paths, Old, Candidate, Actual, D) && Actual.Records.Num() == 2 && !Actual.bNeedsMigration);
	FString Raw;
	TestTrue(TEXT("Never remove the old table behind a reader"), FFileHelper::LoadFileToString(Raw, *Legacy) && Raw == Table);
	HotUpdateSnapshotJson::FObject Root;
	int32 Other;
	TestTrue(TEXT("Keep unknown root and row data"), HotUpdateSnapshotJson::Load(Path, Root)
		&& HotUpdateSnapshotJson::Integer(*Root, TEXT("other"), Other) && Other == 42
		&& Root->GetArrayField(TEXT("versions"))[0]->AsObject()->GetStringField(TEXT("owner")) == TEXT("team"));
	return true;
}

#endif
