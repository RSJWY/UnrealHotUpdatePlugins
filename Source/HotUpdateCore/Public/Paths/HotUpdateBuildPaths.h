// Copyright czm. All Rights Reserved.

#pragma once

#include "Containers/UnrealString.h"

// 保留旧平台编号；使用 int32 使未知整数不会截断成有效平台。
enum class EHotUpdateBuildPlatform : int32
{
	Windows = 0,
	Android = 1,
	IOS = 2,
	Linux = 3,
};

enum class EHotUpdateBuildTextureFormat : int32
{
	ETC2 = 0,
	ASTC = 1,
	DXT = 2,
	Multi = 3,
};

/** 纯路径计算与只读基线定位。不会创建目录、读取或迁移版本注册表。 */
class HOTUPDATECORE_API FHotUpdateBuildPaths
{
public:
	FHotUpdateBuildPaths();
	explicit FHotUpdateBuildPaths(const FString& InSavedDir);

	/** Windows 的 UAT 名是 Win64，版本和 Cooked 目录仍为 Windows。未知目标记录错误并返回空路径。 */
	static FString GetUATPlatformName(EHotUpdateBuildPlatform Platform);
	static FString GetPlatformDirName(EHotUpdateBuildPlatform Platform,
		EHotUpdateBuildTextureFormat Texture = EHotUpdateBuildTextureFormat::Multi);
	FString GetCookedPlatformDir(EHotUpdateBuildPlatform Platform,
		EHotUpdateBuildTextureFormat Texture = EHotUpdateBuildTextureFormat::Multi) const;

	FString GetBuildRootDir() const;
	FString GetBaseBuildRootDir() const;
	FString GetVersionsRootDir() const;
	FString GetCustomPackagesRootDir() const;
	FString GetIoStoreCookRootDir() const;
	FString GetIoStoreTempRootDir() const;
	FString GetLegacyVersionRootDir() const;
	FString GetLegacyBaseBuildRootDir() const;
	FString GetLegacyCustomPackagesRootDir() const;
	FString RemapLegacyBuildPath(const FString& Path) const;

	/** OutputRoot 直接包含 <版本>/<平台>，留空时使用 HotUpdateBuild/Versions。 */
	FString GetVersionDir(const FString& Version, EHotUpdateBuildPlatform Platform,
		EHotUpdateBuildTextureFormat Texture = EHotUpdateBuildTextureFormat::Multi, const FString& OutputRoot = FString()) const;

	/** 指定根只查该根；留空时依次查 Versions、HotUpdateVersions、Base、BaseVersionBuilds。缺失返回空。 */
	FString FindBaseFileManifest(const FString& Version, EHotUpdateBuildPlatform Platform,
		EHotUpdateBuildTextureFormat Texture = EHotUpdateBuildTextureFormat::Multi, const FString& OutputRoot = FString()) const;

private:
	FString SavedDir;
};
