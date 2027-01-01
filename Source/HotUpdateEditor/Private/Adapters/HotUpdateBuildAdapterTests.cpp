// Copyright czm. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS

#include "Adapters/HotUpdateBuildAdapter.h"
#include "Misc/AutomationTest.h"

namespace HotUpdateBuildAdapter
{
	template<typename T>
	static bool SameProperties(const T& A, const T& B)
	{
		return T::StaticStruct()->CompareScriptStruct(&A, &B, 0);
	}

	static constexpr auto TestFlags = EAutomationTestFlags::EditorContext
		| EAutomationTestFlags::CommandletContext | EAutomationTestFlags::EngineFilter;

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBaseRequestTest, "HotUpdate.Core.Config.Base", TestFlags)

	bool FBaseRequestTest::RunTest(const FString& Parameters)
	{
		FHotUpdateBaseVersionBuildConfig Config;
		Config.VersionString = TEXT("2.1.0");
		const auto Defaults = FromBase(Config, {});
		if (!TestTrue(TEXT("Windows defaults"), Defaults.HasValue())) return false;
		const auto& DefaultRequest = *Defaults.GetValue().Request;
		TestTrue(TEXT("Base is not forced to Pak"), DefaultRequest.Kind == EHotUpdateBuildKind::Base
			&& DefaultRequest.Container.Mode == EHotUpdateBuildContainerMode::ProjectDefault);
		TestEqualSensitive(TEXT("Default archive root"), DefaultRequest.OutputRoot, FHotUpdateBuildPaths().GetBaseBuildRootDir());
		const auto Back = ToBase(Defaults.GetValue());
		TestTrue(TEXT("Restore empty output and all defaults"), Back.HasValue() && SameProperties(Config, Back.GetValue()));

		Config.BuildConfiguration = EHotUpdateBuildConfiguration::Shipping;
		Config.Platform = EHotUpdatePlatform::Android;
		Config.AndroidPackageName = TEXT("com.example.game");
		Config.OutputDirectory = TEXT("D:/Build Output");
		Config.bSkipBuild = true;
		Config.bSynchronousMode = true;
		Config.PreCollectedPatchAssetPaths = { TEXT("/Game/Levels/Map") };
		auto& Minimal = Config.MinimalPackageConfig;
		Minimal.bEnableMinimalPackage = true;
		Minimal.WhitelistDirectories.AddDefaulted_GetRef().Path = TEXT("/Game/Start");
		Minimal.DependencyStrategy = EHotUpdateDependencyStrategy::IncludeAll;
		Minimal.PatchChunkStrategy = EHotUpdateChunkStrategy::Size;
		auto& Chunk = Minimal.PatchChunkConfig;
		Chunk.ChunkStrategy = EHotUpdateChunkStrategy::None;
		Chunk.DefaultChunkName = TEXT("Start");
		Chunk.DefaultChunkId = 42;
		Chunk.SizeBasedConfig.MaxChunkSizeMB = 512;
		Chunk.SizeBasedConfig.ChunkNamePrefix = TEXT("Content");
		Chunk.SizeBasedConfig.ChunkIdStart = 5;
		Chunk.SizeBasedConfig.bSortBySize = false;
		const FInputSources Sources{ EHotUpdateInputSource::Collected, EHotUpdateInputSource::Collected };
		for (const auto Texture : { EHotUpdateAndroidTextureFormat::ETC2, EHotUpdateAndroidTextureFormat::ASTC,
			EHotUpdateAndroidTextureFormat::DXT, EHotUpdateAndroidTextureFormat::Multi })
		{
			Config.AndroidTextureFormat = Texture;
			const auto Build = FromBase(Config, Sources);
			if (!TestTrue(TEXT("Android Shipping"), Build.HasValue())) return false;
			const auto& Request = *Build.GetValue().Request;
			TestTrue(TEXT("Preserve Android packaging and both strategies"), Request.Platform == EHotUpdateBuildPlatform::Android
				&& Request.BuildConfiguration == EHotUpdateBuildConfig::Shipping
				&& Request.TextureFormat == static_cast<EHotUpdateBuildTextureFormat>(Texture)
				&& Request.Minimal.PatchStrategy == EHotUpdateBuildChunkStrategy::Size
				&& Request.Minimal.AnalysisStrategy == EHotUpdateBuildChunkStrategy::None);
			TestTrue(TEXT("Collected empty non-assets"), Request.NonAssets.Source == EHotUpdateInputSource::Collected
				&& Request.NonAssets.Paths.IsEmpty() && Request.bSkipBuild && Request.CookMode == EHotUpdateCookMode::Full);
			const auto Legacy = ToBase(Build.GetValue());
			TestTrue(TEXT("Round trip reflected and unreflected fields"), Legacy.HasValue() && SameProperties(Config, Legacy.GetValue())
				&& Legacy.GetValue().PreCollectedPatchAssetPaths == Config.PreCollectedPatchAssetPaths
				&& Legacy.GetValue().PreCollectedNonAssetFiles == Config.PreCollectedNonAssetFiles);
		}
		return !HasAnyErrors();
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPatchRequestTest, "HotUpdate.Core.Config.Patch", TestFlags)

	bool FPatchRequestTest::RunTest(const FString& Parameters)
	{
		FHotUpdatePatchPackageConfig Config;
		Config.PatchVersion = TEXT("1.0.2");
		Config.BaseVersion = TEXT("1.0.1");
		Config.BaseFileManifestPath.FilePath = TEXT("NotRead/1.0.1/filemanifest.json");
		Config.bIncludeDependencies = false;
		Config.bSynchronousMode = true;
		Config.bSkipBuild = true;
		Config.IoStoreConfig.bUseIoStore = true;
		Config.IoStoreConfig.ContainerName = TEXT("Patch_1.0.2_P");
		Config.IoStoreConfig.CompressionFormat = TEXT("Zlib");
		Config.IoStoreConfig.CompressionLevel = 7;
		constexpr auto Texture = EHotUpdateAndroidTextureFormat::Multi;
		const FInputSources Collected{ EHotUpdateInputSource::Collected, EHotUpdateInputSource::Collected };
		const auto Pending = FromPatch(Config, Texture, {});
		const auto Empty = FromPatch(Config, Texture, Collected);
		if (!TestTrue(TEXT("Empty inputs need no scan"), Pending.HasValue() && Empty.HasValue())) return false;
		TestTrue(TEXT("Collected empty differs from uncollected"), *Pending.GetValue().Request != *Empty.GetValue().Request
			&& Pending.GetValue().Request->Assets.Source == EHotUpdateInputSource::Uncollected
			&& Empty.GetValue().Request->Assets.Source == EHotUpdateInputSource::Collected);
		const auto Partial = FromPatch(Config, Texture, { EHotUpdateInputSource::Uncollected, EHotUpdateInputSource::Explicit });
		TestTrue(TEXT("Asset and non-asset states are independent"), Partial.HasValue()
			&& Partial.GetValue().Request->Assets.Source == EHotUpdateInputSource::Uncollected
			&& Partial.GetValue().Request->NonAssets.Source == EHotUpdateInputSource::Explicit
			&& *Partial.GetValue().Request != *Pending.GetValue().Request);
		Config.AssetPaths = { TEXT("/Game/Actor") };
		Config.NonAssetPaths = { TEXT("/Game/Data/tuning.json") };
		for (int32 Mask = 0; Mask < 4; ++Mask)
		{
			Config.bIncrementalCook = (Mask & 1) != 0;
			Config.bSkipCook = (Mask & 2) != 0;
			const auto Build = FromPatch(Config, Texture, Collected);
			if (!TestTrue(TEXT("Valid cook flags"), Build.HasValue())) return false;
			const auto& Request = *Build.GetValue().Request;
			const EHotUpdateCookMode Modes[] = { EHotUpdateCookMode::Full, EHotUpdateCookMode::Incremental,
				EHotUpdateCookMode::Skip, EHotUpdateCookMode::Skip };
			TestTrue(TEXT("Skip before Incremental, independent of SkipBuild"), Request.CookMode == Modes[Mask]
				&& Request.bSkipBuild && !Request.bIncludeDependencies && Build.GetValue().bSynchronousMode);
			TestEqualSensitive(TEXT("Default versions root"), Request.OutputRoot, FHotUpdateBuildPaths().GetVersionsRootDir());
			TestEqualSensitive(TEXT("Direct parent"), Request.ParentVersion, Config.BaseVersion);
			TestEqualSensitive(TEXT("No baseline lookup"), Request.BaselineFile, Config.BaseFileManifestPath.FilePath);
			const auto Legacy = ToPatch(Build.GetValue());
			TestTrue(TEXT("Both original flags and both lists survive"), Legacy.HasValue() && SameProperties(Config, Legacy.GetValue())
				&& Legacy.GetValue().AssetPaths == Config.AssetPaths && Legacy.GetValue().NonAssetPaths == Config.NonAssetPaths
				&& Legacy.GetValue().bSynchronousMode == Config.bSynchronousMode);
		}
		return !HasAnyErrors();
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCustomRequestTest, "HotUpdate.Core.Config.Custom", TestFlags)

	bool FCustomRequestTest::RunTest(const FString& Parameters)
	{
		FHotUpdateCustomPackageConfig Config;
		Config.PatchVersion = TEXT("Custom_20270102_070000");
		Config.Platform = EHotUpdatePlatform::Android;
		Config.AndroidTextureFormat = EHotUpdateAndroidTextureFormat::DXT;
		Config.CustomPakName = TEXT("DLC_21_P");
		Config.PakPriority = 21;
		Config.NonAssetFilePaths = { TEXT("D:/Project/Content/Data/tuning.json") };
		Config.bIncrementalCook = false;
		Config.bSynchronousMode = true;
		Config.IoStoreConfig.bUseIoStore = true;
		const auto Build = FromCustom(Config);
		if (!TestTrue(TEXT("Non-assets only"), Build.HasValue())) return false;
		const auto& Task = Build.GetValue();
		TestEqualSensitive(TEXT("Default custom root"), Task.Request->OutputRoot, FHotUpdateBuildPaths().GetCustomPackagesRootDir());
		TestTrue(TEXT("Explicit empty asset selection"), Task.Request->Assets.Source == EHotUpdateInputSource::Explicit
			&& Task.Request->Assets.Paths.IsEmpty() && Task.Request->NonAssets.Source == EHotUpdateInputSource::Explicit
			&& Task.Request->NonAssets.Paths == Config.NonAssetFilePaths && Task.Request->ParentVersion.IsEmpty());
		const auto Legacy = ToCustom(Task);
		TestTrue(TEXT("Custom name, priority and selection round trip"), Legacy.HasValue() && SameProperties(Config, Legacy.GetValue())
			&& Legacy.GetValue().CustomPakName == Config.CustomPakName && Legacy.GetValue().bSynchronousMode);
		Config.UAssetFilePaths.Add(TEXT("D:/Project/Content/Hero.uasset"));
		Config.OutputDirectory.Path = TEXT("D:/User Output");
		Config.CustomPakName.Reset();
		Config.bIncrementalCook = true;
		const auto Mixed = FromCustom(Config);
		if (!TestTrue(TEXT("Mixed input"), Mixed.HasValue())) return false;
		const auto MixedBack = ToCustom(Mixed.GetValue());
		TestTrue(TEXT("User root and derived-name request round trip"), MixedBack.HasValue()
			&& SameProperties(Config, MixedBack.GetValue()) && MixedBack.GetValue().CustomPakName.IsEmpty()
			&& Mixed.GetValue().Request->CookMode == EHotUpdateCookMode::Incremental);
		Config.PatchVersion.Reset();
		Config.NonAssetFilePaths.Reset();
		TestTrue(TEXT("Request owns its input"), Task.Request->NonAssets.Paths.Num() == 1
			&& Task.Request->TargetVersion == TEXT("Custom_20270102_070000"));
		auto A = Task.Start();
		auto B = Task.Start();
		A.RootBaseVersion = TEXT("1.0.0");
		TestTrue(TEXT("One immutable request, two independent runs"), A.RunId.IsValid() && A.RunId != B.RunId
			&& &A.ContainerTool.Get() != &B.ContainerTool.Get() && &A.Request.Get() == &B.Request.Get()
			&& B.RootBaseVersion.IsEmpty() && !B.ToolResult.IsSet() && !B.Diff.IsSet() && !B.Plan && !B.SourceSnapshot);
		return !HasAnyErrors();
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntryParityTest, "HotUpdate.Core.Config.PanelAndCommandlet", TestFlags)

	bool FEntryParityTest::RunTest(const FString& Parameters)
	{
		// 两个独立输入：面板通用选项 + 控件值，以及 ExecutePatchPackage 已解析的参数。
		FHotUpdatePackageConfig Panel;
		Panel.VersionString = TEXT("2.2.3");
		Panel.BasedOnVersion = TEXT("2.2.2");
		Panel.BaseFileManifestPath = TEXT("D:/History/Android_ASTC/filemanifest.json");
		Panel.OutputDirectory.Path = TEXT("E:/QA Builds");
		Panel.Platform = EHotUpdatePlatform::Android;
		Panel.AndroidTextureFormat = EHotUpdateAndroidTextureFormat::ASTC;
		Panel.OutputFormat = EHotUpdateOutputFormat::IoStore;
		FPatchControls Controls;
		Controls.bIncrementalCook = true;
		Controls.bSkipBuild = true;

		FHotUpdatePatchPackageConfig Cli;
		Cli.PatchVersion = TEXT("2.2.3");
		Cli.BaseVersion = TEXT("2.2.2");
		Cli.BaseFileManifestPath.FilePath = TEXT("D:/History/Android_ASTC/filemanifest.json");
		Cli.OutputDirectory.Path = TEXT("E:/QA Builds");
		Cli.Platform = EHotUpdatePlatform::Android;
		Cli.IoStoreConfig.bUseIoStore = true;
		Cli.bIncrementalCook = true;
		Cli.bSkipBuild = true;
		Cli.bSynchronousMode = true;
		const auto UI = FromPatchPanel(Panel, Controls);
		const auto Command = FromPatch(Cli, EHotUpdateAndroidTextureFormat::ASTC, {});
		if (!TestTrue(TEXT("Both adapters accepted explicit options"), UI.HasValue() && Command.HasValue())) return false;
		TestTrue(TEXT("Same business input independent of dispatch"), *UI.GetValue().Request == *Command.GetValue().Request
			&& !UI.GetValue().bSynchronousMode && Command.GetValue().bSynchronousMode);
		const auto Legacy = ToPatch(UI.GetValue());
		TestTrue(TEXT("Panel produces the old patch options"), Legacy.HasValue() && SameProperties(Cli, Legacy.GetValue()));
		Controls.bSkipCook = true;
		const auto Changed = FromPatchPanel(Panel, Controls);
		TestTrue(TEXT("One changed option breaks equality"), Changed.HasValue()
			&& *Changed.GetValue().Request != *Command.GetValue().Request);
		return !HasAnyErrors();
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FOptionErrorsTest, "HotUpdate.Core.Config.InvalidOptions", TestFlags)

	bool FOptionErrorsTest::RunTest(const FString& Parameters)
	{
		const auto CheckError = [this](const FConversion& Entry, const TCHAR* Code)
		{
			TestTrue(Code, Entry.HasError() && Entry.GetError().Code == FName(Code)
				&& !Entry.GetError().ResourceKey.IsEmpty() && !Entry.GetError().Remedy.IsEmpty());
		};
		FHotUpdatePackageConfig Panel;
		Panel.OutputFormat = EHotUpdateOutputFormat::Both;
		CheckError(FromPatchPanel(Panel, {}), TEXT("UnsupportedOutputFormat"));
		Panel.OutputFormat = EHotUpdateOutputFormat::Pak;
		Panel.ChunkId = 32;
		CheckError(FromPatchPanel(Panel, {}), TEXT("UnsupportedPatchChunks"));

		FHotUpdateBaseVersionBuildConfig Base;
		CheckError(FromBase(Base, {}), TEXT("MissingVersion"));
		Base.VersionString = TEXT("1");
		Base.PreCollectedNonAssetFiles.Add(TEXT("NotScanned"));
		CheckError(FromBase(Base, {}), TEXT("InvalidInputSource"));
		Base.PreCollectedNonAssetFiles.Reset();
		Base.MinimalPackageConfig.PatchChunkStrategy = static_cast<EHotUpdateChunkStrategy>(255);
		CheckError(FromBase(Base, {}), TEXT("InvalidMinimalOptions"));
		Base.MinimalPackageConfig.PatchChunkStrategy = EHotUpdateChunkStrategy::None;
		Base.BuildConfiguration = static_cast<EHotUpdateBuildConfiguration>(255);
		CheckError(FromBase(Base, {}), TEXT("InvalidBuildConfig"));
		Base.BuildConfiguration = EHotUpdateBuildConfiguration::Development;
		Base.Platform = static_cast<EHotUpdatePlatform>(255);
		CheckError(FromBase(Base, {}), TEXT("InvalidPlatform"));
		Base.Platform = EHotUpdatePlatform::Android;
		Base.AndroidTextureFormat = static_cast<EHotUpdateAndroidTextureFormat>(255);
		CheckError(FromBase(Base, {}), TEXT("InvalidTexture"));
		CheckError(FromPatch({}, EHotUpdateAndroidTextureFormat::Multi, {}), TEXT("MissingBaseline"));

		FHotUpdateCustomPackageConfig Custom;
		Custom.PatchVersion = TEXT("custom");
		Custom.PakPriority = -1;
		CheckError(FromCustom(Custom), TEXT("InvalidPakPriority"));
		Custom.PakPriority = 0;
		Custom.CustomPakName = TEXT("Invalid/Name");
		CheckError(FromCustom(Custom), TEXT("InvalidPakName"));
		Custom.CustomPakName = TEXT("Content");
		Custom.IoStoreConfig.CompressionFormat = TEXT("Unknown");
		CheckError(FromCustom(Custom), TEXT("InvalidContainerOptions"));
		Custom.IoStoreConfig.CompressionFormat = TEXT("None");
		Custom.IoStoreConfig.EncryptionKey = TEXT("editor-only-marker");
		const auto Build = FromCustom(Custom);
		if (!TestTrue(TEXT("Defer local resolution"), Build.HasValue())) return false;
		const auto& Task = Build.GetValue();
		const auto Missing = ToCustom(Task);
		TestTrue(TEXT("Never fall back or reveal local input"), Task.Request->Container.bRequiresLocalKey
			&& Missing.HasError() && !Missing.GetError().Message.Contains(Custom.IoStoreConfig.EncryptionKey));
		TestTrue(TEXT("Kind mismatch"), ToBase(Task).HasError() && ToPatch(Task).HasError());
		return !HasAnyErrors();
	}
}

#endif // WITH_DEV_AUTOMATION_TESTS
