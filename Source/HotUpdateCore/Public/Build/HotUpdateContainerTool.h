// Copyright czm. All Rights Reserved.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"

enum class EHotUpdateBuildContainerMode : uint8
{
	ProjectDefault,
	Pak,
	IoStore,
};

struct FHotUpdateContainerOptions
{
	FString ContainerName;
	FString CompressionFormat = TEXT("Oodle");
	int32 CompressionLevel = 4;
	bool bEncryptIndex = false;
	bool bEncryptContent = false;
	bool bRequiresLocalKey = false;
	EHotUpdateBuildContainerMode Mode = EHotUpdateBuildContainerMode::Pak;

	bool operator==(const FHotUpdateContainerOptions&) const = default;
};

struct FHotUpdateContainerToolInput
{
	FHotUpdateContainerOptions Options;
	TArray<FString> AssetPaths; // UE 包和非资产的虚拟路径
	FString OutputPath; // 不含容器扩展名
	FString CookedPlatformDir;
};

struct FHotUpdateContainerToolFile
{
	FString Path;
	int64 Size = 0;
};

/** 本次工具输出，不代替发布前的产物收集与完整性校验。 */
struct FHotUpdateContainerToolResult
{
	bool bSuccess = false;
	FString ErrorMessage;
	TArray<FHotUpdateContainerToolFile> Files;
	int64 ContainerSize = 0;
	int32 FileCount = 0; // 旧生成器统计的是输入条目数，不是输出文件数
};

class IHotUpdateContainerTool
{
public:
	virtual ~IHotUpdateContainerTool() = default;
	virtual FHotUpdateContainerToolResult Build(const FHotUpdateContainerToolInput& Input) = 0;
};
