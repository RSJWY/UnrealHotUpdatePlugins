// Copyright czm. All Rights Reserved.

#include "Paths/HotUpdateBuildPaths.h"
#include "HotUpdateCore.h"
#include "Containers/Array.h"
#include "Logging/LogMacros.h"
#include "Misc/Paths.h"

FHotUpdateBuildPaths::FHotUpdateBuildPaths()
	: FHotUpdateBuildPaths(FPaths::ProjectSavedDir())
{
}

FHotUpdateBuildPaths::FHotUpdateBuildPaths(const FString& InSavedDir)
	: SavedDir(InSavedDir)
{
}

FString FHotUpdateBuildPaths::GetUATPlatformName(EHotUpdateBuildPlatform Platform)
{
	return Platform == EHotUpdateBuildPlatform::Windows ? TEXT("Win64") : GetPlatformDirName(Platform);
}

FString FHotUpdateBuildPaths::GetPlatformDirName(EHotUpdateBuildPlatform Platform, EHotUpdateBuildTextureFormat Texture)
{
	switch (Platform)
	{
	case EHotUpdateBuildPlatform::Windows: return TEXT("Windows");
	case EHotUpdateBuildPlatform::IOS:     return TEXT("IOS");
	case EHotUpdateBuildPlatform::Linux:   return TEXT("Linux");
	case EHotUpdateBuildPlatform::Android:
		switch (Texture)
		{
		case EHotUpdateBuildTextureFormat::ETC2:  return TEXT("Android_ETC2");
		case EHotUpdateBuildTextureFormat::ASTC:  return TEXT("Android_ASTC");
		case EHotUpdateBuildTextureFormat::DXT:   return TEXT("Android_DXT");
		case EHotUpdateBuildTextureFormat::Multi: return TEXT("Android");
		default:
			UE_LOG(LogHotUpdateCore, Error, TEXT("Unknown HotUpdate Android texture format: %d"), static_cast<int32>(Texture));
			return {};
		}
	default:
		UE_LOG(LogHotUpdateCore, Error, TEXT("Unknown HotUpdate platform: %d"), static_cast<int32>(Platform));
		return {};
	}
}

FString FHotUpdateBuildPaths::GetCookedPlatformDir(EHotUpdateBuildPlatform Platform, EHotUpdateBuildTextureFormat Texture) const
{
	const FString Dir = GetPlatformDirName(Platform, Texture);
	return Dir.IsEmpty() ? FString() : SavedDir / TEXT("Cooked") / Dir;
}

FString FHotUpdateBuildPaths::GetBuildRootDir() const
{
	return SavedDir / TEXT("HotUpdateBuild");
}

FString FHotUpdateBuildPaths::GetBaseBuildRootDir() const
{
	return GetBuildRootDir() / TEXT("Base");
}

FString FHotUpdateBuildPaths::GetVersionsRootDir() const
{
	return GetBuildRootDir() / TEXT("Versions");
}

FString FHotUpdateBuildPaths::GetCustomPackagesRootDir() const
{
	return GetBuildRootDir() / TEXT("CustomPackages");
}

FString FHotUpdateBuildPaths::GetIoStoreCookRootDir() const
{
	return GetBuildRootDir() / TEXT("IoStoreCook");
}

FString FHotUpdateBuildPaths::GetIoStoreTempRootDir() const
{
	return GetBuildRootDir() / TEXT("Temp") / TEXT("IoStore");
}

FString FHotUpdateBuildPaths::GetLegacyVersionRootDir() const
{
	return SavedDir / TEXT("HotUpdateVersions");
}

FString FHotUpdateBuildPaths::GetLegacyBaseBuildRootDir() const
{
	return SavedDir / TEXT("BaseVersionBuilds");
}

FString FHotUpdateBuildPaths::GetLegacyCustomPackagesRootDir() const
{
	return SavedDir / TEXT("HotUpdateCustomPackages");
}

FString FHotUpdateBuildPaths::GetVersionDir(const FString& Version, EHotUpdateBuildPlatform Platform,
	EHotUpdateBuildTextureFormat Texture, const FString& OutputRoot) const
{
	const FString Dir = GetPlatformDirName(Platform, Texture);
	// 版本只能占一层目录，不能借它离开指定根或查到无版本的清单。
	if (Dir.IsEmpty() || Version.IsEmpty() || Version == TEXT(".") || Version == TEXT("..")
		|| Version.Contains(TEXT("/")) || Version.Contains(TEXT("\\")) || Version.Contains(TEXT(":")))
	{
		return {};
	}
	return FPaths::Combine(OutputRoot.IsEmpty() ? GetVersionsRootDir() : OutputRoot, Version, Dir);
}

FString FHotUpdateBuildPaths::FindBaseFileManifest(const FString& Version, EHotUpdateBuildPlatform Platform,
	EHotUpdateBuildTextureFormat Texture, const FString& OutputRoot) const
{
	const TArray<FString> Roots = OutputRoot.IsEmpty()
		? TArray<FString>{ GetVersionsRootDir(), GetLegacyVersionRootDir(), GetBaseBuildRootDir(), GetLegacyBaseBuildRootDir() }
		: TArray<FString>{ OutputRoot };
	for (const FString& Root : Roots)
	{
		const FString Dir = GetVersionDir(Version, Platform, Texture, Root);
		if (Dir.IsEmpty())
		{
			return {};
		}
		const FString Candidate = Dir / TEXT("filemanifest.json");
		if (FPaths::FileExists(Candidate))
		{
			return Candidate;
		}
	}
	return {};
}

FString FHotUpdateBuildPaths::RemapLegacyBuildPath(const FString& Path) const
{
	if (Path.IsEmpty())
	{
		return Path;
	}

	FString NormalizedPath = Path;
	FPaths::NormalizeDirectoryName(NormalizedPath);
	const struct
	{
		FString Legacy;
		FString Current;
	} Mappings[] = {
		{ GetLegacyVersionRootDir(), GetVersionsRootDir() },
		{ GetLegacyBaseBuildRootDir(), GetBaseBuildRootDir() },
		{ GetLegacyCustomPackagesRootDir(), GetCustomPackagesRootDir() },
	};
	for (const auto& Mapping : Mappings)
	{
		FString Prefix = Mapping.Legacy;
		FPaths::NormalizeDirectoryName(Prefix);
		Prefix.AppendChar('/');
		if (NormalizedPath.StartsWith(Prefix, ESearchCase::IgnoreCase))
		{
			FString NewRoot = Mapping.Current;
			FPaths::NormalizeDirectoryName(NewRoot);
			return NewRoot / NormalizedPath.Mid(Prefix.Len());
		}
	}
	return Path;
}
