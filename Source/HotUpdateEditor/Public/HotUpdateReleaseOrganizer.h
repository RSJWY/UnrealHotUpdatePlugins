// Copyright czm. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "HotUpdateEditorTypes.h"

enum class EHotUpdateReleaseLayout : uint8
{
	Online,
	Offline
};

struct FHotUpdateReleaseOrganizeConfig
{
	FHotUpdateEditorVersionInfo TargetVersion;
	FString OutputDirectory;
	EHotUpdateReleaseLayout Layout = EHotUpdateReleaseLayout::Online;
	bool bAllowRollback = false;
	/** 测试或高级调用方可注入来源目录解析；为空时使用版本注册表。 */
	TFunction<FString(const FString& OriginVersion)> ResolveSourceDirectory;
};

struct FHotUpdateReleaseOrganizeResult
{
	bool bSuccess = false;
	FString OutputDirectory;
	FString ErrorMessage;
	int32 FileCount = 0;
	int64 TotalBytes = 0;
};

/** 将分散的版本构建产物整理成联机发布目录或离线直读目录。 */
class HOTUPDATEEDITOR_API FHotUpdateReleaseOrganizer
{
public:
	static FHotUpdateReleaseOrganizeResult Organize(const FHotUpdateReleaseOrganizeConfig& Config);
};
