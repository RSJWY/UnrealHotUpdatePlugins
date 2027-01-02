// Copyright czm. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS

#include "Planning/PatchBaselineResolver.h"
#include "Core/HotUpdateTypes.h"
#include "HAL/FileManager.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "Misc/Guid.h"
#include "Misc/Paths.h"

namespace HotUpdateBaselineTests
{
	using FResolver = FHotUpdatePatchBaselineResolver;
	using EMode = EHotUpdateBuildContainerMode;

	static const FString Chain = TEXT(R"({
		"version":{"version":"1.0.1","platform":"Windows","assetFormat":"iostore"},
		"packageKind":1,"baseVersion":"1.0.0",
		"files":[{"filePath":"/Game/Hero","fileSize":3,"fileHash":"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"}],
		"containers":[
			{"containerName":"pakchunk1","containerType":"patch","originVersion":"1.0.0",
			"pakPath":"Paks/pakchunk1.pak","pakSize":1,"pakHash":"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
			"utocPath":"Paks/pakchunk1.utoc","utocSize":2,"utocHash":"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb",
			"ucasPath":"Paks/pakchunk1.ucas","ucasSize":3,"ucasHash":"cccccccccccccccccccccccccccccccccccccccc",
			"additionalFiles":[{"path":"Paks/pakchunk1_s1.ucas","size":4,"hash":"dddddddddddddddddddddddddddddddddddddddd"}]},
			{"containerName":"Patch_1.0.1_P","containerType":"patch_pak","originVersion":"1.0.1",
			"pakPath":"Paks/Patch_1.0.1_P.pak","pakSize":5,"pakHash":"eeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeee"}
		]})");

	static const FString OldBase = TEXT(R"({
		"version":{"version":"1.0.9","platform":"Windows"},"containers":[],
		"files":[{"filePath":"/Game/Hero","fileSize":3,"fileHash":"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"}]})");

	static FString Row(const TCHAR* Version, const TCHAR* Parent, int32 Platform = 0, const FString& Path = {})
	{
		return FString::Printf(TEXT(R"({"versionString":"%s","packageKind":%d,"baseVersion":"%s","platform":%d,
			"fileManifestPath":"%s","utocPath":"","createdTime":"2026-01-01T00:00:00Z","assetCount":1,"packageSize":5})"),
			Version, *Parent ? 1 : 0, Parent, Platform, *Path.ReplaceCharWithEscapedChar());
	}

	static FString Registry(const FString& Rows)
	{
		return TEXT("{\"versions\":[") + Rows + TEXT("]}");
	}

	struct FFixture
	{
		const FString Root = FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir()
			/ TEXT("Automation/HotUpdate/Baseline") / FGuid::NewGuid().ToString(EGuidFormats::Digits));
		const FHotUpdateBuildPaths Paths{ Root };
		const FString Portable = Root / TEXT("import/9.9.9/other.json");
		const FString Table = Paths.GetBuildRootDir() / TEXT("VersionRegistry.json");
		const bool bOwned = !FPaths::DirectoryExists(Root) && IFileManager::Get().MakeDirectory(*Root, true);
		TArray<FString> Written;

		bool Save(const FString& Path, const FString& Text)
		{
			if (!bOwned || !FPaths::IsUnderDirectory(Path, Root)
				|| !IFileManager::Get().MakeDirectory(*FPaths::GetPath(Path), true))
			{
				return false;
			}
			Written.AddUnique(Path);
			return FFileHelper::SaveStringToFile(Text, *Path, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
		}

		~FFixture()
		{
			auto& Files = IFileManager::Get();
			for (const auto& Path : Written)
			{
				Files.Delete(*Path);
				FString Dir = FPaths::GetPath(Path);
				while (Dir != Root && FPaths::IsUnderDirectory(Dir, Root) && Files.DeleteDirectory(*Dir))
				{
					Dir = FPaths::GetPath(Dir);
				}
			}
			if (bOwned)
			{
				Files.DeleteDirectory(*Root);
			}
		}

		FHotUpdateBuildRequest Request() const
		{
			FHotUpdateBuildRequest Result;
			Result.Kind = EHotUpdateBuildKind::Patch;
			Result.ParentVersion = TEXT("1.0.1");
			Result.TargetVersion = TEXT("1.0.2");
			Result.BaselineFile = Portable;
			Result.Container.Mode = EMode::Pak;
			return Result;
		}

		bool Rejected(const FHotUpdateBuildRequest& Input, FName Code) const
		{
			const auto Before = Input;
			const auto Result = FResolver::Resolve(Input, Paths);
			return Input == Before && !Result.bSuccess && !Result.Source.Manifest && Result.Source.Snapshot.Entries.IsEmpty()
				&& Result.Identity.TargetVersion.IsEmpty() && !Result.Diagnostics.IsEmpty()
				&& Result.Diagnostics[0].Severity == EHotUpdateDiagnosticSeverity::Error
				&& Result.Diagnostics[0].Code == Code && !Result.Diagnostics[0].Remedy.IsEmpty();
		}
	};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateBaselineChainTest, "HotUpdate.Core.Plan.Baseline.Chain",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateBaselineChainTest::RunTest(const FString& Parameters)
{
	using namespace HotUpdateBaselineTests;
	FFixture Run;
	if (!TestTrue(TEXT("Portable patch, no local history"), Run.Save(Run.Portable, Chain)))
	{
		return false;
	}
	const auto Request = Run.Request();
	const auto Before = Request;
	const auto Result = FResolver::Resolve(Request, Run.Paths);
	const auto& Id = Result.Identity;
	TestTrue(TEXT("File content, not path; source snapshot and identity are bound"), Result.bSuccess && Request == Before
		&& Result.FileManifestPath == Run.Portable && Result.Source.Snapshot.Version == TEXT("1.0.1")
		&& Result.Source.Snapshot.Entries.Num() == 1 && !Result.Source.FileManifestHash.IsEmpty()
		&& Id.ParentVersion == TEXT("1.0.1") && Id.GetRegistryBaseVersion() == TEXT("1.0.1")
		&& Id.RootBaseVersion == TEXT("1.0.0") && Id.GetManifestBaseVersion() == TEXT("1.0.0")
		&& Id.TargetVersion == TEXT("1.0.2") && Id.GetNewContainerOriginVersion() == TEXT("1.0.2"));
	const auto Inherited = Result.GetInheritedContainers();
	TestTrue(TEXT("Keep minimal chunk, sidecar and previous Pak in source order"), Inherited.Num() == 2
		&& Inherited[0].OriginVersion == TEXT("1.0.0") && Inherited[0].AdditionalFiles.Num() == 1
		&& Inherited[0].AdditionalFiles[0].Path == TEXT("Paks/pakchunk1_s1.ucas") && Inherited[0].GetTotalSize() == 10
		&& Inherited[1].OriginVersion == TEXT("1.0.1") && Inherited[1].PakFile.Path == TEXT("Paks/Patch_1.0.1_P.pak"));
	TestTrue(TEXT("Keep chain format distinct from UFS-capable request until diff"),
		Id.AssetFormat == EMode::IoStore && Id.RequestedMode == EMode::Pak && Id.HasFormatMismatch());
	TestFalse(TEXT("No build root created"), FPaths::DirectoryExists(Run.Paths.GetBuildRootDir()));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateBaselineExplicitTest, "HotUpdate.Core.Plan.Baseline.Explicit",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateBaselineExplicitTest::RunTest(const FString& Parameters)
{
	using namespace HotUpdateBaselineTests;
	FFixture Run;
	auto Request = Run.Request();
	const FString Relative = TEXT("1.0.1/Windows/filemanifest.json");
	if (!TestTrue(TEXT("Valid alternative exists"), Run.Save(Run.Paths.GetVersionsRootDir() / Relative, Chain)))
	{
		return false;
	}
	Request.BaselineFile = Run.Paths.GetLegacyVersionRootDir() / Relative;
	TestTrue(TEXT("Explicit missing file is not remapped"), Run.Rejected(Request, TEXT("MissingBaseline")));
	Request.BaselineFile = Run.Portable;
	const auto Reject = [&](const TCHAR* What, const FString& Text, FName Code)
	{
		TestTrue(What, Run.Save(Run.Portable, Text) && Run.Rejected(Request, Code));
	};
	Reject(TEXT("Broken JSON"), TEXT("{"), TEXT("InvalidManifest"));
	Reject(TEXT("Wrong direct version"), Chain.Replace(TEXT("1.0.1"), TEXT("1.0.3")), TEXT("VersionMismatch"));
	Reject(TEXT("Wrong platform"), Chain.Replace(TEXT("Windows"), TEXT("Linux")), TEXT("PlatformMismatch"));
	Reject(TEXT("Invalid format"), Chain.Replace(TEXT("iostore"), TEXT("other")), TEXT("InvalidIdentity"));
	Reject(TEXT("Cannot guess patch root"), Chain.Replace(TEXT("\"baseVersion\":\"1.0.0\","), TEXT("")), TEXT("InvalidHistory"));
	Reject(TEXT("Future inherited origin"), Chain.Replace(TEXT("\"originVersion\":\"1.0.0\""),
		TEXT("\"originVersion\":\"1.0.2\"")), TEXT("InvalidHistory"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateBaselineVersionTest, "HotUpdate.Core.Plan.Baseline.Versions",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateBaselineVersionTest::RunTest(const FString& Parameters)
{
	using namespace HotUpdateBaselineTests;
	FFixture Run;
	auto Request = Run.Request();
	Request.ParentVersion = TEXT("1.0.9");
	Request.TargetVersion = TEXT("1.0.10");
	if (!TestTrue(TEXT("Old full base"), Run.Save(Run.Portable, OldBase)))
	{
		return false;
	}
	const auto Result = FResolver::Resolve(Request, Run.Paths);
	TestTrue(TEXT("Numeric order; old full base only infers root, not format"), Result.bSuccess
		&& Result.Identity.RootBaseVersion == TEXT("1.0.9") && Result.GetInheritedContainers().IsEmpty()
		&& Result.Identity.AssetFormat == EMode::ProjectDefault && !Result.Identity.HasFormatMismatch()
		&& Result.Diagnostics.ContainsByPredicate([](const auto& D) { return D.Code == TEXT("UnknownAssetFormat"); }));
	for (const TCHAR* Version : { TEXT("1.0.9"), TEXT("1.0.9.0"), TEXT("1.0.09"), TEXT("1.0.8") })
	{
		Request.TargetVersion = Version;
		TestTrue(Version, Run.Rejected(Request, TEXT("InvalidVersionOrder")));
	}
	for (const TCHAR* Version : { TEXT(""), TEXT("1..10"), TEXT("1.0.2147483648"), TEXT("1.0.10.1.0") })
	{
		Request.TargetVersion = Version;
		TestTrue(TEXT("Invalid target"), Run.Rejected(Request, TEXT("InvalidTargetVersion")));
	}
	Request.TargetVersion = TEXT("1.0.10");
	Request.ParentVersion = TEXT("../1.0.9");
	TestTrue(TEXT("No path or version inference"), Run.Rejected(Request, TEXT("InvalidParentVersion")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateBaselineLookupTest, "HotUpdate.Core.Plan.Baseline.Lookup",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateBaselineLookupTest::RunTest(const FString& Parameters)
{
	using namespace HotUpdateBaselineTests;
	FFixture Run;
	auto Request = Run.Request();
	Request.BaselineFile.Reset();
	Request.Platform = EHotUpdateBuildPlatform::Android;
	Request.TextureFormat = EHotUpdateBuildTextureFormat::ASTC;
	Request.OutputRoot = Run.Root / TEXT("other-output");
	const auto Before = Request;
	for (const auto& Dir : { Run.Paths.GetLegacyBaseBuildRootDir(), Run.Paths.GetBaseBuildRootDir(),
		Run.Paths.GetLegacyVersionRootDir(), Run.Paths.GetVersionsRootDir() })
	{
		const FString Path = Dir / TEXT("1.0.1/Android_ASTC/filemanifest.json");
		if (!TestTrue(TEXT("Add next candidate"), Run.Save(Path, Chain.Replace(TEXT("Windows"), TEXT("Android")))))
		{
			return false;
		}
		const auto Result = FResolver::Resolve(Request, Run.Paths);
		TestTrue(*Path, Result.bSuccess && Result.FileManifestPath == Path && Request == Before
			&& Result.Identity.Platform == Request.Platform && Result.Source.Platform == TEXT("Android"));
	}
	TestFalse(TEXT("Output root is not a baseline or an output of resolution"), FPaths::DirectoryExists(Request.OutputRoot));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateBaselineRegistryTest, "HotUpdate.Core.Plan.Baseline.Registry",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateBaselineRegistryTest::RunTest(const FString& Parameters)
{
	using namespace HotUpdateBaselineTests;
	FFixture Run;
	auto Request = Run.Request();
	Request.BaselineFile.Reset();
	const FString Legacy = Run.Paths.GetLegacyVersionRootDir() / TEXT("VersionRegistry.json");
	const FString Middle = Run.Paths.GetVersionsRootDir() / TEXT("VersionRegistry.json");
	const FString OldPath = Run.Paths.GetLegacyVersionRootDir() / TEXT("custom/history.json");
	const FString Moved = Run.Paths.GetVersionsRootDir() / TEXT("custom/history.json");
	const FString Rows = Row(TEXT("1.0.1"), TEXT("1.0.0"), 0, OldPath) + TEXT(",") + Row(TEXT("1.0.0"), TEXT(""))
		+ TEXT(",") + Row(TEXT("1.0.1"), TEXT(""), 3) + TEXT(",") + Row(TEXT("1.0.2"), TEXT("1.0.1"));
	const FString Text = Registry(Rows);
	if (!TestTrue(TEXT("Old registry with moved custom manifest"), Run.Save(Legacy, Text) && Run.Save(Moved, Chain)))
	{
		return false;
	}
	auto& Files = IFileManager::Get();
	const auto Stamp = Files.GetTimeStamp(*Legacy);
	const auto Result = FResolver::Resolve(Request, Run.Paths);
	FString After;
	TestTrue(TEXT("No migration, replacement, deletion or cross-platform merge"), Result.bSuccess
		&& Result.FileManifestPath == Moved && Files.GetTimeStamp(*Legacy) == Stamp
		&& FFileHelper::LoadFileToString(After, *Legacy) && After == Text && !FPaths::FileExists(Run.Table)
		&& !FPaths::FileExists(Middle) && !FPaths::FileExists(OldPath));
	TestTrue(TEXT("Intermediate registry takes precedence; unreadable is not absent"),
		Run.Save(Middle, TEXT("{")) && Run.Rejected(Request, TEXT("InvalidRegistry")));
	TestTrue(TEXT("Current registry wins"), Run.Save(Run.Table, Text) && FResolver::Resolve(Request, Run.Paths).bSuccess);
	Request.BaselineFile = Moved;
	const auto Reject = [&](const TCHAR* What, const FString& Entries, FName Code)
	{
		TestTrue(What, Run.Save(Run.Table, Registry(Entries)) && Run.Rejected(Request, Code));
	};
	const FString Parent = Row(TEXT("1.0.1"), TEXT("1.0.0"));
	Reject(TEXT("Wrong kind"), Row(TEXT("1.0.1"), TEXT("")), TEXT("RegistryConflict"));
	Reject(TEXT("Wrong root"), Row(TEXT("1.0.1"), TEXT("0.9")), TEXT("RegistryConflict"));
	Reject(TEXT("Target registered with another parent"), Row(TEXT("1.0.2"), TEXT("1.0.0")), TEXT("RegistryConflict"));
	Reject(TEXT("Cycle"), Parent + TEXT(",") + Row(TEXT("1.0.0"), TEXT("1.0.1")), TEXT("RegistryCycle"));
	Reject(TEXT("Only foreign ancestor"), Parent + TEXT(",") + Row(TEXT("1.0.0"), TEXT(""), 3), TEXT("RegistryPlatformMismatch"));
	Reject(TEXT("Invalid platform not Windows"), Row(TEXT("1.0.1"), TEXT("1.0.0"), 99), TEXT("InvalidRegistry"));
	Reject(TEXT("Ambiguous parent"), Parent + TEXT(",") + Parent, TEXT("InvalidRegistry"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateBaselineOriginsTest, "HotUpdate.Core.Plan.Baseline.HistoricalOrigins",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateBaselineOriginsTest::RunTest(const FString& Parameters)
{
	using namespace HotUpdateBaselineTests;
	// 完整首包没有下载容器。故意倒置两个补丁的记录顺序，验证身份检查不重排挂载顺序。
	const FString History = TEXT(R"({
		"version":{"version":"1.0.2","platform":"Windows","assetFormat":"pak"},"packageKind":1,"baseVersion":"1.0.0",
		"files":[{"filePath":"/Game/tuning.json","fileSize":3,"fileHash":"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"}],
		"containers":[
			{"containerName":"Second","containerType":"patch_pak","originVersion":"1.0.2",
			"pakPath":"Paks/Second.pak","pakSize":2,"pakHash":"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"},
			{"containerName":"First","containerType":"patch_pak","originVersion":"1.0.1",
			"pakPath":"Paks/First.pak","pakSize":1,"pakHash":"cccccccccccccccccccccccccccccccccccccccc"}
		]})");
	FFixture Run;
	auto Request = Run.Request();
	Request.ParentVersion = TEXT("1.0.2");
	Request.TargetVersion = TEXT("1.0.3");
	if (!TestTrue(TEXT("Portable full-base chain"), Run.Save(Run.Portable, History)))
	{
		return false;
	}
	const auto Portable = FResolver::Resolve(Request, Run.Paths);
	const auto Inherited = Portable.GetInheritedContainers();
	TestTrue(TEXT("No table required; retain order"), Portable.bSuccess && Inherited.Num() == 2
		&& Inherited[0].OriginVersion == TEXT("1.0.2") && Inherited[1].OriginVersion == TEXT("1.0.1"));
	const FString First = Row(TEXT("1.0.1"), TEXT("1.0.0"));
	const FString Second = Row(TEXT("1.0.2"), TEXT("1.0.1"));
	const FString Skipped = Row(TEXT("1.0.2"), TEXT("1.0.0"));
	const FString Foreign = Row(TEXT("1.0.1"), TEXT("1.0.0"), 3);
	const auto WithRows = [&](const FString& Rows) { return Run.Save(Run.Table, Registry(Rows)); };
	TestTrue(TEXT("Known edge may end at a missing record"), WithRows(Second) && FResolver::Resolve(Request, Run.Paths).bSuccess);
	TestTrue(TEXT("Known edge cannot skip a required origin even without its record"),
		WithRows(Skipped) && Run.Rejected(Request, TEXT("RegistryConflict")));
	TestTrue(TEXT("Full registry cannot skip first patch either"),
		WithRows(First + TEXT(",") + Skipped + TEXT(",") + Row(TEXT("1.0.0"), TEXT("")))
		&& Run.Rejected(Request, TEXT("RegistryConflict")));
	TestTrue(TEXT("Disconnected historical origin registered as a different base"),
		WithRows(Row(TEXT("1.0.1"), TEXT(""))) && Run.Rejected(Request, TEXT("RegistryConflict")));
	TestTrue(TEXT("Disconnected origin only on another platform"),
		WithRows(Foreign) && Run.Rejected(Request, TEXT("RegistryPlatformMismatch")));
	TestTrue(TEXT("A local match is isolated from its foreign namesake"), WithRows(Foreign + TEXT(",") + First + TEXT(",") + Second)
		&& FResolver::Resolve(Request, Run.Paths).bSuccess);
	TestTrue(TEXT("History edges use numeric order across 9 and 10"),
		Run.Save(Run.Portable, History.Replace(TEXT("1.0.2"), TEXT("1.0.10")).Replace(TEXT("1.0.1\""), TEXT("1.0.9\"")))
		&& WithRows(Row(TEXT("1.0.10"), TEXT("1.0.9"))));
	Request.ParentVersion = TEXT("1.0.10");
	Request.TargetVersion = TEXT("1.0.11");
	TestTrue(TEXT("10 inherits 9"), FResolver::Resolve(Request, Run.Paths).bSuccess);
	return true;
}

#endif
