// Copyright czm. All Rights Reserved.

#include "HotUpdateUtils.h"
#include "HotUpdateDiffToolProjection.h"
#include "GeneralProjectSettings.h"
#include "Core/HotUpdateTypes.h"
#include "Misc/ConfigCacheIni.h"
#include "Paths/HotUpdateBuildPaths.h"
#include "Misc/Paths.h"
#include "Misc/FileHelper.h"
#include "Dom/JsonObject.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"

// 本地化文本命名空间
#define LOCTEXT_NAMESPACE "HotUpdateUtils"

namespace HotUpdateUtils
{
	// 旧反射枚举留在 Editor，边界锁定编号；未知值原样交给 Core 诊断。
	static EHotUpdateBuildPlatform ToBuildPlatform(EHotUpdatePlatform Platform)
	{
		static_assert(static_cast<EHotUpdateBuildPlatform>(EHotUpdatePlatform::Windows) == EHotUpdateBuildPlatform::Windows);
		static_assert(static_cast<EHotUpdateBuildPlatform>(EHotUpdatePlatform::Android) == EHotUpdateBuildPlatform::Android);
		static_assert(static_cast<EHotUpdateBuildPlatform>(EHotUpdatePlatform::IOS) == EHotUpdateBuildPlatform::IOS);
		static_assert(static_cast<EHotUpdateBuildPlatform>(EHotUpdatePlatform::Linux) == EHotUpdateBuildPlatform::Linux);
		return static_cast<EHotUpdateBuildPlatform>(Platform);
	}

	static EHotUpdateBuildTextureFormat ToBuildTexture(EHotUpdateAndroidTextureFormat Texture)
	{
		static_assert(static_cast<EHotUpdateBuildTextureFormat>(EHotUpdateAndroidTextureFormat::ETC2) == EHotUpdateBuildTextureFormat::ETC2);
		static_assert(static_cast<EHotUpdateBuildTextureFormat>(EHotUpdateAndroidTextureFormat::ASTC) == EHotUpdateBuildTextureFormat::ASTC);
		static_assert(static_cast<EHotUpdateBuildTextureFormat>(EHotUpdateAndroidTextureFormat::DXT) == EHotUpdateBuildTextureFormat::DXT);
		static_assert(static_cast<EHotUpdateBuildTextureFormat>(EHotUpdateAndroidTextureFormat::Multi) == EHotUpdateBuildTextureFormat::Multi);
		return static_cast<EHotUpdateBuildTextureFormat>(Texture);
	}
}

FString HotUpdateUtils::GetPlatformString(EHotUpdatePlatform Platform)
{
	return GetPlatformDirName(Platform);
}

FString HotUpdateUtils::GetPlatformDirectoryName(EHotUpdatePlatform Platform)
{
	return FHotUpdateBuildPaths::GetUATPlatformName(ToBuildPlatform(Platform));
}

FString HotUpdateUtils::GetPlatformDirName(EHotUpdatePlatform Platform, EHotUpdateAndroidTextureFormat AndroidTextureFormat)
{
	return FHotUpdateBuildPaths::GetPlatformDirName(ToBuildPlatform(Platform), ToBuildTexture(AndroidTextureFormat));
}

FString HotUpdateUtils::GetCookedPlatformDir(EHotUpdatePlatform Platform)
{
	return GetCookedPlatformDir(Platform, EHotUpdateAndroidTextureFormat::Multi);
}

FString HotUpdateUtils::GetCookedPlatformDir(EHotUpdatePlatform Platform, EHotUpdateAndroidTextureFormat AndroidTextureFormat)
{
	return FHotUpdateBuildPaths().GetCookedPlatformDir(ToBuildPlatform(Platform), ToBuildTexture(AndroidTextureFormat));
}

FString HotUpdateUtils::ExtractVersionFromManifest(const FString& ManifestPath)
{
	FString JsonString;
	if (!FFileHelper::LoadFileToString(JsonString, *ManifestPath))
	{
		return TEXT("");
	}

	TSharedPtr<FJsonObject> JsonObject;
	TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(JsonString);
	if (!FJsonSerializer::Deserialize(Reader, JsonObject) || !JsonObject.IsValid())
	{
		return TEXT("");
	}

	// 新格式：version.version
	const TSharedPtr<FJsonObject>* VersionObj;
	if (JsonObject->TryGetObjectField(TEXT("version"), VersionObj))
	{
		FString Version;
		if (VersionObj->Get()->TryGetStringField(TEXT("version"), Version))
		{
			return Version;
		}
	}

	// 旧格式：versionInfo.versionString
	const TSharedPtr<FJsonObject>* VersionInfoObj;
	if (JsonObject->TryGetObjectField(TEXT("versionInfo"), VersionInfoObj))
	{
		FString VersionString;
		if (VersionInfoObj->Get()->TryGetStringField(TEXT("versionString"), VersionString))
		{
			return VersionString;
		}
	}

	return TEXT("");
}

void HotUpdateUtils::CalculateAssetDiff(
	const TArray<FString>& CurrentPaths,
	const TMap<FString, FString>& CurrentHashes,
	const TMap<FString, int64>& CurrentSizes,
	const TMap<FString, FString>& BaseHashes,
	const TMap<FString, int64>& BaseSizes,
	TArray<FString>& OutChangedAssets,
	FHotUpdateDiffReport& OutReport)
{
	// 旧 Builder 的枚举范围和追加次序独立于哈希表；不能把未选择的额外哈希当作新增。
	TMap<FString, FHotUpdateAssetDiff*> Order;
	for (const auto& Pair : BaseHashes) Order.Add(Pair.Key, nullptr);
	for (const FString& Path : CurrentPaths) Order.Add(Path, nullptr);
	const auto Snapshot = [&Order](const auto& Hashes, const auto& Sizes)
	{
		FHotUpdateSourceSnapshot Result;
		Result.Entries.Reserve(Hashes.Num());
		for (const auto& Pair : Order)
		{
			if (const FString* Hash = Hashes.Find(Pair.Key))
			{
				auto& Entry = Result.Entries.AddDefaulted_GetRef();
				Entry.Key = Pair.Key;
				Entry.SourceHash = *Hash;
				Entry.SourceBytes = Sizes.FindRef(Pair.Key);
			}
		}
		Result.Status = Result.Entries.IsEmpty() ? EHotUpdateInputStatus::Empty : EHotUpdateInputStatus::Ready;
		return Result;
	};
	FHotUpdateDiffOptions Options;
	Options.bHistoryOnly = true;
	auto Report = HotUpdateDiffTool::Project(HotUpdateDiff::CompareSnapshots(
		Snapshot(BaseHashes, BaseSizes), Snapshot(CurrentHashes, CurrentSizes), Options));
	for (auto* Group : { &Report.AddedAssets, &Report.ModifiedAssets, &Report.DeletedAssets, &Report.UnchangedAssets })
	{
		for (auto& Row : *Group) Order.FindChecked(Row.AssetPath) = &Row;
	}
	for (const auto& Pair : Order)
	{
		if (!Pair.Value) continue;
		auto& Diff = *Pair.Value;
		switch (Diff.ChangeType)
		{
		case EHotUpdateFileChangeType::Added:
			Diff.ChangeDescription = FString::Printf(TEXT("新增资源 (%lld bytes)"), Diff.NewSize);
			OutChangedAssets.Add(Pair.Key);
			OutReport.AddedAssets.Add(MoveTemp(Diff));
			break;
		case EHotUpdateFileChangeType::Modified:
			Diff.ChangeDescription = FString::Printf(TEXT("修改资源 (大小变化: %lld bytes)"), Diff.GetSizeDifference());
			OutChangedAssets.Add(Pair.Key);
			OutReport.ModifiedAssets.Add(MoveTemp(Diff));
			break;
		case EHotUpdateFileChangeType::Deleted:
			Diff.ChangeDescription = FString::Printf(TEXT("删除资源 (%lld bytes)"), Diff.OldSize);
			OutReport.DeletedAssets.Add(MoveTemp(Diff));
			break;
		case EHotUpdateFileChangeType::Unchanged:
			OutReport.UnchangedAssets.Add(MoveTemp(Diff));
			break;
		}
	}
}

FText HotUpdateUtils::GetPlatformDisplayName(EHotUpdatePlatform Platform)
{
	switch (Platform)
	{
	case EHotUpdatePlatform::Windows:
		return LOCTEXT("PlatformWindows", "Windows");
	case EHotUpdatePlatform::Android:
		return LOCTEXT("PlatformAndroid", "Android");
	case EHotUpdatePlatform::IOS:
		return LOCTEXT("PlatformIOS", "iOS");
	case EHotUpdatePlatform::Linux:
		return LOCTEXT("PlatformLinux", "Linux");
	default:
		return LOCTEXT("PlatformWindows", "Windows");
	}
}

FText HotUpdateUtils::GetTextureFormatDisplayName(EHotUpdateAndroidTextureFormat TextureFormat)
{
	switch (TextureFormat)
	{
	case EHotUpdateAndroidTextureFormat::ETC2:
		return LOCTEXT("TextureFormatETC2", "ETC2");
	case EHotUpdateAndroidTextureFormat::ASTC:
		return LOCTEXT("TextureFormatASTC", "ASTC");
	case EHotUpdateAndroidTextureFormat::DXT:
		return LOCTEXT("TextureFormatDXT", "DXT");
	case EHotUpdateAndroidTextureFormat::Multi:
		return LOCTEXT("TextureFormatMulti", "Multi");
	default:
		return LOCTEXT("TextureFormatETC2", "ETC2");
	}
}

FText HotUpdateUtils::GetBuildConfigDisplayName(EHotUpdateBuildConfiguration BuildConfig)
{
	switch (BuildConfig)
	{
	case EHotUpdateBuildConfiguration::DebugGame:
		return LOCTEXT("BuildConfigDebugGame", "DebugGame (包含调试信息)");
	case EHotUpdateBuildConfiguration::Development:
		return LOCTEXT("BuildConfigDevelopment", "Development");
	case EHotUpdateBuildConfiguration::Shipping:
		return LOCTEXT("BuildConfigShipping", "Shipping (发布构建)");
	default:
		return LOCTEXT("BuildConfigDevelopment", "Development");
	}
}

FText HotUpdateUtils::GetChunkStrategyDisplayName(EHotUpdateChunkStrategy ChunkStrategy)
{
	switch (ChunkStrategy)
	{
	case EHotUpdateChunkStrategy::None:
		return LOCTEXT("ChunkStrategyNone", "不分包");
	case EHotUpdateChunkStrategy::Size:
		return LOCTEXT("ChunkStrategySize", "按大小分包");
	default:
		return LOCTEXT("ChunkStrategyNone", "不分包");
	}
}

FText HotUpdateUtils::GetDependencyStrategyDisplayName(EHotUpdateDependencyStrategy DependencyStrategy)
{
	switch (DependencyStrategy)
	{
	case EHotUpdateDependencyStrategy::IncludeAll:
		return LOCTEXT("DependencyIncludeAll", "包含所有依赖");
	case EHotUpdateDependencyStrategy::HardOnly:
		return LOCTEXT("DependencyHardOnly", "仅硬依赖");
	case EHotUpdateDependencyStrategy::SoftOnly:
		return LOCTEXT("DependencySoftOnly", "仅软依赖");
	case EHotUpdateDependencyStrategy::None:
		return LOCTEXT("DependencyNone", "不包含依赖");
	default:
		return LOCTEXT("DependencyHardOnly", "仅硬依赖");
	}
}

FString HotUpdateUtils::FormatFileSize(int64 Size)
{
	if (Size < 1024)
	{
		return FString::Printf(TEXT("%lld B"), Size);
	}
	else if (Size < 1024 * 1024)
	{
		return FString::Printf(TEXT("%.2f KB"), Size / 1024.0);
	}
	else if (Size < 1024 * 1024 * 1024)
	{
		return FString::Printf(TEXT("%.2f MB"), Size / (1024.0 * 1024.0));
	}
	else
	{
		return FString::Printf(TEXT("%.2f GB"), Size / (1024.0 * 1024.0 * 1024.0));
	}
}

FString HotUpdateUtils::GetBuildRootDir()
{
	return FHotUpdateBuildPaths().GetBuildRootDir();
}

FString HotUpdateUtils::GetBaseBuildRootDir()
{
	return FHotUpdateBuildPaths().GetBaseBuildRootDir();
}

FString HotUpdateUtils::GetVersionsRootDir()
{
	return FHotUpdateBuildPaths().GetVersionsRootDir();
}

FString HotUpdateUtils::GetCustomPackagesRootDir()
{
	return FHotUpdateBuildPaths().GetCustomPackagesRootDir();
}

FString HotUpdateUtils::GetIoStoreCookRootDir()
{
	return FHotUpdateBuildPaths().GetIoStoreCookRootDir();
}

FString HotUpdateUtils::GetIoStoreTempRootDir()
{
	return FHotUpdateBuildPaths().GetIoStoreTempRootDir();
}

FString HotUpdateUtils::GetLegacyVersionRootDir()
{
	return FHotUpdateBuildPaths().GetLegacyVersionRootDir();
}

FString HotUpdateUtils::GetLegacyBaseBuildRootDir()
{
	return FHotUpdateBuildPaths().GetLegacyBaseBuildRootDir();
}

FString HotUpdateUtils::GetLegacyCustomPackagesRootDir()
{
	return FHotUpdateBuildPaths().GetLegacyCustomPackagesRootDir();
}

FString HotUpdateUtils::FindBaseFileManifest(const FString& VersionString, EHotUpdatePlatform Platform,
	EHotUpdateAndroidTextureFormat AndroidTextureFormat)
{
	return FHotUpdateBuildPaths().FindBaseFileManifest(VersionString, ToBuildPlatform(Platform), ToBuildTexture(AndroidTextureFormat));
}

FString HotUpdateUtils::RemapLegacyBuildPath(const FString& Path)
{
	return FHotUpdateBuildPaths().RemapLegacyBuildPath(Path);
}

#undef LOCTEXT_NAMESPACE

bool HotUpdateUtils::ApplyProjectVersion(const FString& Version, FString& Error)
{
	if (!IsInGameThread() || !FHotUpdateVersionInfo::FromString(Version).bIsValid)
	{
		Error = TEXT("版本号应为 1 到 4 段非负整数，例如 1.0.0；请在游戏线程应用。");
		return false;
	}
	UGeneralProjectSettings* Settings = GetMutableDefault<UGeneralProjectSettings>();
	const FString Filename = Settings->GetDefaultConfigFilename();
	FConfigFile Config;
	if (!FPaths::FileExists(Filename)) { Error = TEXT("无法读取项目配置: ") + Filename; return false; }
	Config.Read(Filename);
	Config.SetString(TEXT("/Script/EngineSettings.GeneralProjectSettings"), TEXT("ProjectVersion"), *Version);
	if (!Config.Write(Filename)) { Error = TEXT("无法保存项目版本，请检查配置文件写入权限: ") + Filename; return false; }
	FConfigFile Saved;
	FString Persisted;
	Saved.Read(Filename);
	if (!Saved.GetString(TEXT("/Script/EngineSettings.GeneralProjectSettings"), TEXT("ProjectVersion"), Persisted) || Persisted != Version)
	{
		Error = TEXT("项目版本写入后校验失败");
		return false;
	}
	Settings->ProjectVersion = Version;
	GConfig->SetString(TEXT("/Script/EngineSettings.GeneralProjectSettings"), TEXT("ProjectVersion"), *Version, GGameIni);
	return true;
}
