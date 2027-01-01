// Copyright czm. All Rights Reserved.

#pragma once

#include "Build/HotUpdateContainerTool.h"
#include "Paths/HotUpdateBuildPaths.h"

enum class EHotUpdateBuildKind : uint8 { Base, Patch, Custom };
enum class EHotUpdateCookMode : uint8 { Full, Incremental, Skip };
enum class EHotUpdateBuildConfig : uint8 { DebugGame, Development, Shipping };
enum class EHotUpdateBuildDependency : uint8 { IncludeAll, HardOnly, SoftOnly, None };
enum class EHotUpdateBuildChunkStrategy : uint8 { None, Size };
enum class EHotUpdateInputSource : uint8 { Uncollected, Collected, Explicit };

/** 两类输入可独立收集。空数组既可能是已完成的结果，也可能是显式的空选择。 */
struct FHotUpdateBuildInputs
{
	EHotUpdateInputSource Source = EHotUpdateInputSource::Uncollected;
	TArray<FString> Paths;

	bool operator==(const FHotUpdateBuildInputs&) const = default;
};

struct FHotUpdateBuildMinimalOptions
{
	bool bEnabled = false;
	TArray<FString> WhitelistDirectories;
	EHotUpdateBuildDependency Dependency = EHotUpdateBuildDependency::HardOnly;
	// 旧 Builder 执行时以外层策略为准，保留内层配置以便原样返回编辑器。
	EHotUpdateBuildChunkStrategy PatchStrategy = EHotUpdateBuildChunkStrategy::None;
	EHotUpdateBuildChunkStrategy AnalysisStrategy = EHotUpdateBuildChunkStrategy::Size;
	FString DefaultChunkName;
	int32 DefaultChunkId = -1;
	int32 MaxChunkSizeMB = 256;
	FString ChunkNamePrefix;
	int32 ChunkIdStart = 0;
	bool bSortBySize = true;

	bool operator==(const FHotUpdateBuildMinimalOptions&) const = default;
};

/** 只含业务输入。调度方式、控件、配置对象及本机敏感参数均不随请求传递。 */
struct FHotUpdateBuildRequest
{
	EHotUpdateBuildKind Kind = EHotUpdateBuildKind::Base;
	FString TargetVersion;
	FString ParentVersion; // 直接比较基准，不能用原始首包版本覆盖
	FString BaselineFile;
	EHotUpdateBuildPlatform Platform = EHotUpdateBuildPlatform::Windows;
	EHotUpdateBuildTextureFormat TextureFormat = EHotUpdateBuildTextureFormat::Multi;
	FString OutputRoot;
	EHotUpdateCookMode CookMode = EHotUpdateCookMode::Full;
	bool bSkipBuild = false;
	FHotUpdateContainerOptions Container;
	FHotUpdateBuildInputs Assets;
	FHotUpdateBuildInputs NonAssets;

	// 首包
	EHotUpdateBuildConfig BuildConfiguration = EHotUpdateBuildConfig::Development;
	FString AndroidPackageName;
	FHotUpdateBuildMinimalOptions Minimal;

	// 补丁
	bool bIncludeDependencies = true;

	// 自定义包
	FString CustomPakName;
	int32 PakPriority = 0;

	bool operator==(const FHotUpdateBuildRequest&) const = default;
};
