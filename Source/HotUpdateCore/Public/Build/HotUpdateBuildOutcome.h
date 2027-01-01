// Copyright czm. All Rights Reserved.

#pragma once

#include "Build/HotUpdateBuildRequest.h"
#include "Containers/Map.h"
#include "Misc/Timespan.h"
#include "UObject/NameTypes.h"

enum class EHotUpdateDiagnosticSeverity : uint8 { Info, Warning, Error };
enum class EHotUpdateBuildStatus : uint8 { Failed, Blocked, Cancelled, NoChanges, Succeeded };

struct FHotUpdateDiagnostic
{
	FName Code;
	EHotUpdateDiagnosticSeverity Severity = EHotUpdateDiagnosticSeverity::Error;
	FName Step;
	FString ResourceKey;
	FString Message;
	FString Remedy;
};

/** 旧差异报告的值投影；只传数据，不在边界重新分类或计算差异。 */
struct FHotUpdateBuildChange
{
	FString AssetPath;
	int64 OldSize = 0;
	int64 NewSize = 0;
	FString OldHash;
	FString NewHash;
	FString ChangeDescription;
};

struct FHotUpdateBuildDiff
{
	FString BaseVersion;
	FString TargetVersion;
	TArray<FHotUpdateBuildChange> Added;
	TArray<FHotUpdateBuildChange> Modified;
	TArray<FHotUpdateBuildChange> Deleted;
	TArray<FHotUpdateBuildChange> Unchanged;
};

struct FHotUpdateBuildArtifacts
{
	FString OutputDirectory;
	FString ExecutablePath;
	FString FileManifestPath;
	FString ManifestPath;
	FString PrimaryContainerPath; // Pak 或 Utoc
	FString DataContainerPath;
	int64 ContainerSize = 0;
	int32 AssetCount = 0;
	TArray<FHotUpdateContainerToolFile> Files;
};

struct FHotUpdateBuildOutcome
{
	EHotUpdateBuildKind Kind = EHotUpdateBuildKind::Base;
	EHotUpdateBuildStatus Status = EHotUpdateBuildStatus::Failed;
	TArray<FHotUpdateDiagnostic> Diagnostics;
	FHotUpdateBuildArtifacts Artifacts;
	FString ReportPath;
	FString TargetVersion;
	FString ParentVersion;
	FString RootBaseVersion;
	EHotUpdateBuildPlatform Platform = EHotUpdateBuildPlatform::Windows;
	FHotUpdateBuildDiff Diff;
	TMap<FName, FTimespan> StepDurations;
};
