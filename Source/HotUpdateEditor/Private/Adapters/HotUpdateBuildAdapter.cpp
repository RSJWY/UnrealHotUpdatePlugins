// Copyright czm. All Rights Reserved.

#include "Adapters/HotUpdateBuildAdapter.h"
#include "Adapters/HotUpdateContainerToolAdapter.h"

namespace HotUpdateBuildAdapter
{
	static FHotUpdateDiagnostic Invalid(FName Code, const TCHAR* Field, const TCHAR* Message)
	{
		return { Code, EHotUpdateDiagnosticSeverity::Error, TEXT("AdaptRequest"), Field,
			Message, TEXT("请检查对应的构建选项后重新提交。") };
	}

	static bool ValidInputs(const FHotUpdateBuildInputs& Inputs)
	{
		switch (Inputs.Source)
		{
		case EHotUpdateInputSource::Uncollected:
			return Inputs.Paths.IsEmpty(); // 状态与数据矛盾时拒绝，而非按数量推断收集状态
		case EHotUpdateInputSource::Collected:
		case EHotUpdateInputSource::Explicit:
			return true;
		default:
			return false;
		}
	}

	static FConversion Freeze(FHotUpdateBuildRequest&& Request, bool bSynchronous, bool bIncrementalWhenSkipped = false)
	{
		if (Request.Platform < EHotUpdateBuildPlatform::Windows || Request.Platform > EHotUpdateBuildPlatform::Linux)
		{
			return MakeError(Invalid(TEXT("InvalidPlatform"), TEXT("Platform"), TEXT("未知目标平台")));
		}
		if (Request.TextureFormat < EHotUpdateBuildTextureFormat::ETC2 || Request.TextureFormat > EHotUpdateBuildTextureFormat::Multi)
		{
			return MakeError(Invalid(TEXT("InvalidTexture"), TEXT("AndroidTextureFormat"), TEXT("未知纹理格式")));
		}
		if (Request.TargetVersion.TrimStartAndEnd().IsEmpty())
		{
			return MakeError(Invalid(TEXT("MissingVersion"), TEXT("TargetVersion"), TEXT("缺少目标版本")));
		}
		const bool bAssetsValid = ValidInputs(Request.Assets);
		if (!bAssetsValid || !ValidInputs(Request.NonAssets))
		{
			return MakeError(Invalid(TEXT("InvalidInputSource"), bAssetsValid ? TEXT("NonAssets") : TEXT("Assets"),
				TEXT("输入列表与收集状态不一致")));
		}
		if (Request.Kind != EHotUpdateBuildKind::Base)
		{
			if (const TCHAR* Error = HotUpdateContainerAdapter::ValidateOptions(Request.Container))
			{
				return MakeError(Invalid(TEXT("InvalidContainerOptions"), TEXT("IoStoreConfig"), Error));
			}
		}
		const bool bDefault = Request.OutputRoot.IsEmpty();
		if (bDefault)
		{
			const FHotUpdateBuildPaths Paths;
			switch (Request.Kind)
			{
			case EHotUpdateBuildKind::Base:   Request.OutputRoot = Paths.GetBaseBuildRootDir(); break;
			case EHotUpdateBuildKind::Patch:  Request.OutputRoot = Paths.GetVersionsRootDir(); break;
			case EHotUpdateBuildKind::Custom: Request.OutputRoot = Paths.GetCustomPackagesRootDir(); break;
			}
		}
		return MakeValue(FInvocation{ MakeShared<FHotUpdateBuildRequest>(MoveTemp(Request)), bSynchronous, bDefault, bIncrementalWhenSkipped });
	}

	FHotUpdateBuildContext FInvocation::Start(FString LocalKey) const
	{
		return FHotUpdateBuildContext(Request, MakeShared<FHotUpdateContainerToolAdapter>(MoveTemp(LocalKey)));
	}

	// 下列普通枚举与旧 UENUM 一一对应，转换前锁定编号并检查范围。
	static_assert(static_cast<EHotUpdateBuildConfig>(EHotUpdateBuildConfiguration::DebugGame) == EHotUpdateBuildConfig::DebugGame);
	static_assert(static_cast<EHotUpdateBuildConfig>(EHotUpdateBuildConfiguration::Development) == EHotUpdateBuildConfig::Development);
	static_assert(static_cast<EHotUpdateBuildConfig>(EHotUpdateBuildConfiguration::Shipping) == EHotUpdateBuildConfig::Shipping);
	static_assert(static_cast<EHotUpdateBuildDependency>(EHotUpdateDependencyStrategy::IncludeAll) == EHotUpdateBuildDependency::IncludeAll);
	static_assert(static_cast<EHotUpdateBuildDependency>(EHotUpdateDependencyStrategy::HardOnly) == EHotUpdateBuildDependency::HardOnly);
	static_assert(static_cast<EHotUpdateBuildDependency>(EHotUpdateDependencyStrategy::SoftOnly) == EHotUpdateBuildDependency::SoftOnly);
	static_assert(static_cast<EHotUpdateBuildDependency>(EHotUpdateDependencyStrategy::None) == EHotUpdateBuildDependency::None);
	static_assert(static_cast<EHotUpdateBuildChunkStrategy>(EHotUpdateChunkStrategy::None) == EHotUpdateBuildChunkStrategy::None);
	static_assert(static_cast<EHotUpdateBuildChunkStrategy>(EHotUpdateChunkStrategy::Size) == EHotUpdateBuildChunkStrategy::Size);

	FConversion FromBase(const FHotUpdateBaseVersionBuildConfig& Config, FInputSources Sources)
	{
		const auto& Minimal = Config.MinimalPackageConfig;
		const auto& Chunk = Minimal.PatchChunkConfig;
		const auto& Size = Chunk.SizeBasedConfig;
		if (Config.BuildConfiguration > EHotUpdateBuildConfiguration::Shipping)
		{
			return MakeError(Invalid(TEXT("InvalidBuildConfig"), TEXT("BuildConfiguration"), TEXT("未知构建配置")));
		}
		if (Minimal.DependencyStrategy > EHotUpdateDependencyStrategy::None
			|| Minimal.PatchChunkStrategy > EHotUpdateChunkStrategy::Size || Chunk.ChunkStrategy > EHotUpdateChunkStrategy::Size
			|| (Minimal.bEnableMinimalPackage && Minimal.PatchChunkStrategy == EHotUpdateChunkStrategy::Size && Size.MaxChunkSizeMB <= 0))
		{
			return MakeError(Invalid(TEXT("InvalidMinimalOptions"), TEXT("MinimalPackageConfig"), TEXT("最小包依赖或分包配置无效")));
		}

		FHotUpdateBuildRequest Request;
		Request.Kind = EHotUpdateBuildKind::Base;
		Request.TargetVersion = Config.VersionString;
		Request.Platform = static_cast<EHotUpdateBuildPlatform>(Config.Platform);
		Request.TextureFormat = static_cast<EHotUpdateBuildTextureFormat>(Config.AndroidTextureFormat);
		Request.OutputRoot = Config.OutputDirectory;
		Request.BuildConfiguration = static_cast<EHotUpdateBuildConfig>(Config.BuildConfiguration);
		Request.AndroidPackageName = Config.AndroidPackageName;
		Request.bSkipBuild = Config.bSkipBuild;
		Request.Container.Mode = EHotUpdateBuildContainerMode::ProjectDefault;
		Request.Assets = { Sources.Assets, Config.PreCollectedPatchAssetPaths };
		Request.NonAssets = { Sources.NonAssets, Config.PreCollectedNonAssetFiles };
		auto& Out = Request.Minimal;
		Out.bEnabled = Minimal.bEnableMinimalPackage;
		for (const FDirectoryPath& Dir : Minimal.WhitelistDirectories)
		{
			Out.WhitelistDirectories.Add(Dir.Path);
		}
		Out.Dependency = static_cast<EHotUpdateBuildDependency>(Minimal.DependencyStrategy);
		Out.PatchStrategy = static_cast<EHotUpdateBuildChunkStrategy>(Minimal.PatchChunkStrategy);
		Out.AnalysisStrategy = static_cast<EHotUpdateBuildChunkStrategy>(Chunk.ChunkStrategy);
		Out.DefaultChunkName = Chunk.DefaultChunkName;
		Out.DefaultChunkId = Chunk.DefaultChunkId;
		Out.MaxChunkSizeMB = Size.MaxChunkSizeMB;
		Out.ChunkNamePrefix = Size.ChunkNamePrefix;
		Out.ChunkIdStart = Size.ChunkIdStart;
		Out.bSortBySize = Size.bSortBySize;
		return Freeze(MoveTemp(Request), Config.bSynchronousMode);
	}

	static FConversion MakePatch(const FHotUpdatePatchPackageConfig& Config, EHotUpdateAndroidTextureFormat Texture,
		FInputSources Sources, bool bHasLocalKey)
	{
		if (Config.BaseVersion.IsEmpty() || Config.BaseFileManifestPath.FilePath.IsEmpty())
		{
			return MakeError(Invalid(TEXT("MissingBaseline"), TEXT("BaseVersion/BaseFileManifestPath"), TEXT("缺少直接基准版本或基准清单路径")));
		}
		FHotUpdateBuildRequest Request;
		Request.Kind = EHotUpdateBuildKind::Patch;
		Request.TargetVersion = Config.PatchVersion;
		Request.ParentVersion = Config.BaseVersion;
		Request.BaselineFile = Config.BaseFileManifestPath.FilePath;
		Request.Platform = static_cast<EHotUpdateBuildPlatform>(Config.Platform);
		Request.TextureFormat = static_cast<EHotUpdateBuildTextureFormat>(Texture);
		Request.OutputRoot = Config.OutputDirectory.Path;
		Request.bIncludeDependencies = Config.bIncludeDependencies;
		Request.CookMode = Config.bSkipCook ? EHotUpdateCookMode::Skip
			: Config.bIncrementalCook ? EHotUpdateCookMode::Incremental : EHotUpdateCookMode::Full;
		Request.bSkipBuild = Config.bSkipBuild;
		Request.Container = HotUpdateContainerAdapter::FromLegacy(Config.IoStoreConfig);
		Request.Container.bRequiresLocalKey |= bHasLocalKey;
		Request.Assets = { Sources.Assets, Config.AssetPaths };
		Request.NonAssets = { Sources.NonAssets, Config.NonAssetPaths };
		return Freeze(MoveTemp(Request), Config.bSynchronousMode, Config.bSkipCook && Config.bIncrementalCook);
	}

	FConversion FromPatch(const FHotUpdatePatchPackageConfig& Config, EHotUpdateAndroidTextureFormat Texture, FInputSources Sources)
	{
		return MakePatch(Config, Texture, Sources, false);
	}

	FConversion FromPatchPanel(const FHotUpdatePackageConfig& Config, const FPatchControls& Controls)
	{
		if (Config.OutputFormat != EHotUpdateOutputFormat::Pak && Config.OutputFormat != EHotUpdateOutputFormat::IoStore)
		{
			return MakeError(Invalid(TEXT("UnsupportedOutputFormat"), TEXT("OutputFormat"), TEXT("补丁请求只支持单一容器格式")));
		}
		// 旧面板持久化这些选项，但补丁 Builder 没有相应参数，不能悄悄丢弃非默认选择。
		const FHotUpdatePackageConfig Defaults;
		if (Config.ChunkId != Defaults.ChunkId || Config.ChunkStrategy != Defaults.ChunkStrategy
			|| Config.MaxChunkSizeMB != Defaults.MaxChunkSizeMB || Config.MinimalPackageConfig.bEnableMinimalPackage)
		{
			return MakeError(Invalid(TEXT("UnsupportedPatchChunks"), TEXT("ChunkStrategy"), TEXT("旧补丁入口不支持独立分包或最小包")));
		}
		FHotUpdatePatchPackageConfig Patch;
		Patch.PatchVersion = Config.VersionString;
		Patch.BaseVersion = Config.BasedOnVersion;
		Patch.BaseFileManifestPath.FilePath = Config.BaseFileManifestPath;
		Patch.Platform = Config.Platform;
		Patch.OutputDirectory = Config.OutputDirectory;
		Patch.bIncludeDependencies = Config.bIncludeDependencies;
		Patch.bSkipCook = Controls.bSkipCook;
		Patch.bIncrementalCook = Controls.bIncrementalCook;
		Patch.bSkipBuild = Controls.bSkipBuild;
		Patch.IoStoreConfig.CompressionFormat = Config.bEnableCompression ? TEXT("Oodle") : TEXT("None");
		Patch.IoStoreConfig.CompressionLevel = Config.CompressionLevel;
		Patch.IoStoreConfig.bUseIoStore = Config.OutputFormat == EHotUpdateOutputFormat::IoStore;
		Patch.IoStoreConfig.bEncryptIndex = Controls.bEncryptIndex;
		Patch.IoStoreConfig.bEncryptContent = Controls.bEncryptContent;
		return MakePatch(Patch, Config.AndroidTextureFormat, {}, Controls.bHasLocalKey);
	}

	FConversion FromCustom(const FHotUpdateCustomPackageConfig& Config)
	{
		if (Config.PakPriority < 0)
		{
			return MakeError(Invalid(TEXT("InvalidPakPriority"), TEXT("PakPriority"), TEXT("容器优先级不能为负")));
		}
		if (!Config.CustomPakName.IsEmpty() && !HotUpdateContainerAdapter::IsValidName(Config.CustomPakName))
		{
			return MakeError(Invalid(TEXT("InvalidPakName"), TEXT("CustomPakName"), TEXT("自定义包名必须是单个有效文件名")));
		}
		FHotUpdateBuildRequest Request;
		Request.Kind = EHotUpdateBuildKind::Custom;
		Request.TargetVersion = Config.PatchVersion;
		Request.Platform = static_cast<EHotUpdateBuildPlatform>(Config.Platform);
		Request.TextureFormat = static_cast<EHotUpdateBuildTextureFormat>(Config.AndroidTextureFormat);
		Request.OutputRoot = Config.OutputDirectory.Path;
		Request.CookMode = Config.bIncrementalCook ? EHotUpdateCookMode::Incremental : EHotUpdateCookMode::Full;
		Request.bSkipBuild = Config.bSkipBuild;
		Request.Container = HotUpdateContainerAdapter::FromLegacy(Config.IoStoreConfig);
		Request.Assets = { EHotUpdateInputSource::Explicit, Config.UAssetFilePaths };
		Request.NonAssets = { EHotUpdateInputSource::Explicit, Config.NonAssetFilePaths };
		Request.PakPriority = Config.PakPriority;
		Request.CustomPakName = Config.CustomPakName;
		return Freeze(MoveTemp(Request), Config.bSynchronousMode);
	}

	TValueOrError<FHotUpdateBaseVersionBuildConfig, FHotUpdateDiagnostic> ToBase(const FInvocation& Invocation)
	{
		const auto& Request = *Invocation.Request;
		if (Request.Kind != EHotUpdateBuildKind::Base)
		{
			return MakeError(Invalid(TEXT("WrongKind"), TEXT("Kind"), TEXT("不是首包请求")));
		}
		FHotUpdateBaseVersionBuildConfig Config;
		Config.VersionString = Request.TargetVersion;
		Config.Platform = static_cast<EHotUpdatePlatform>(Request.Platform);
		Config.AndroidTextureFormat = static_cast<EHotUpdateAndroidTextureFormat>(Request.TextureFormat);
		Config.BuildConfiguration = static_cast<EHotUpdateBuildConfiguration>(Request.BuildConfiguration);
		Config.AndroidPackageName = Request.AndroidPackageName;
		Config.OutputDirectory = Invocation.bUsedDefaultOutput ? FString() : Request.OutputRoot;
		Config.bSkipBuild = Request.bSkipBuild;
		Config.bSynchronousMode = Invocation.bSynchronousMode;
		Config.PreCollectedPatchAssetPaths = Request.Assets.Paths;
		Config.PreCollectedNonAssetFiles = Request.NonAssets.Paths;
		const auto& In = Request.Minimal;
		auto& Minimal = Config.MinimalPackageConfig;
		Minimal.bEnableMinimalPackage = In.bEnabled;
		for (const FString& Path : In.WhitelistDirectories)
		{
			Minimal.WhitelistDirectories.AddDefaulted_GetRef().Path = Path;
		}
		Minimal.DependencyStrategy = static_cast<EHotUpdateDependencyStrategy>(In.Dependency);
		Minimal.PatchChunkStrategy = static_cast<EHotUpdateChunkStrategy>(In.PatchStrategy);
		auto& Chunk = Minimal.PatchChunkConfig;
		Chunk.ChunkStrategy = static_cast<EHotUpdateChunkStrategy>(In.AnalysisStrategy);
		Chunk.DefaultChunkName = In.DefaultChunkName;
		Chunk.DefaultChunkId = In.DefaultChunkId;
		auto& Size = Chunk.SizeBasedConfig;
		Size.MaxChunkSizeMB = In.MaxChunkSizeMB;
		Size.ChunkNamePrefix = In.ChunkNamePrefix;
		Size.ChunkIdStart = In.ChunkIdStart;
		Size.bSortBySize = In.bSortBySize;
		return MakeValue(MoveTemp(Config));
	}

	template<typename TConfig>
	static bool RestoreContainerBuild(const FInvocation& Invocation, const FString& LocalKey, TConfig& Config)
	{
		const auto& Request = *Invocation.Request;
		Config.PatchVersion = Request.TargetVersion;
		Config.Platform = static_cast<EHotUpdatePlatform>(Request.Platform);
		Config.OutputDirectory.Path = Invocation.bUsedDefaultOutput ? FString() : Request.OutputRoot;
		Config.bIncrementalCook = Request.CookMode == EHotUpdateCookMode::Incremental || Invocation.bIncrementalWhenSkipped;
		Config.bSkipBuild = Request.bSkipBuild;
		Config.bSynchronousMode = Invocation.bSynchronousMode;
		return HotUpdateContainerAdapter::ToLegacy(Request.Container, LocalKey, Config.IoStoreConfig);
	}

	TValueOrError<FHotUpdatePatchPackageConfig, FHotUpdateDiagnostic> ToPatch(const FInvocation& Invocation, const FString& LocalKey)
	{
		const auto& Request = *Invocation.Request;
		if (Request.Kind != EHotUpdateBuildKind::Patch)
		{
			return MakeError(Invalid(TEXT("WrongKind"), TEXT("Kind"), TEXT("不是补丁请求")));
		}
		FHotUpdatePatchPackageConfig Config;
		if (!RestoreContainerBuild(Invocation, LocalKey, Config))
		{
			return MakeError(Invalid(TEXT("UnresolvedContainer"), TEXT("IoStoreConfig"), TEXT("无法还原本机容器配置")));
		}
		Config.BaseVersion = Request.ParentVersion;
		Config.BaseFileManifestPath.FilePath = Request.BaselineFile;
		Config.bIncludeDependencies = Request.bIncludeDependencies;
		Config.bSkipCook = Request.CookMode == EHotUpdateCookMode::Skip;
		Config.AssetPaths = Request.Assets.Paths;
		Config.NonAssetPaths = Request.NonAssets.Paths;
		return MakeValue(MoveTemp(Config));
	}

	TValueOrError<FHotUpdateCustomPackageConfig, FHotUpdateDiagnostic> ToCustom(const FInvocation& Invocation, const FString& LocalKey)
	{
		const auto& Request = *Invocation.Request;
		if (Request.Kind != EHotUpdateBuildKind::Custom)
		{
			return MakeError(Invalid(TEXT("WrongKind"), TEXT("Kind"), TEXT("不是自定义包请求")));
		}
		FHotUpdateCustomPackageConfig Config;
		if (!RestoreContainerBuild(Invocation, LocalKey, Config))
		{
			return MakeError(Invalid(TEXT("UnresolvedContainer"), TEXT("IoStoreConfig"), TEXT("无法还原本机容器配置")));
		}
		Config.AndroidTextureFormat = static_cast<EHotUpdateAndroidTextureFormat>(Request.TextureFormat);
		Config.UAssetFilePaths = Request.Assets.Paths;
		Config.NonAssetFilePaths = Request.NonAssets.Paths;
		Config.PakPriority = Request.PakPriority;
		Config.CustomPakName = Request.CustomPakName;
		return MakeValue(MoveTemp(Config));
	}
}
