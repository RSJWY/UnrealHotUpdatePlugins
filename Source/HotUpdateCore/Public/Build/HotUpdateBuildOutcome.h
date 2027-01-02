// Copyright czm. All Rights Reserved.

#pragma once

#include "Build/HotUpdateBuildRequest.h"
#include "Containers/Map.h"
#include "Misc/Guid.h"
#include "Misc/Timespan.h"
#include "Templates/SharedPointer.h"
#include "UObject/NameTypes.h"

struct FHotUpdatePatchPlan;

enum class EHotUpdateDiagnosticSeverity : uint8 { Info, Warning, Error };
// Ready 仅表示只读预览可继续；正式构建只有确认提交后才能返回 Succeeded。
enum class EHotUpdateBuildStatus : uint8 { Failed, Blocked, Cancelled, NoChanges, Succeeded, Ready };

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
	FGuid RunId;
	TSharedPtr<const FHotUpdatePatchPlan> Plan;

	/** 命令行正常退出不代表生成了新版本。 */
	bool IsNormalExit() const
	{
		return (Status == EHotUpdateBuildStatus::Succeeded || Status == EHotUpdateBuildStatus::NoChanges
			|| Status == EHotUpdateBuildStatus::Ready) && !Diagnostics.ContainsByPredicate([](const auto& Item)
		{
			return Item.Severity == EHotUpdateDiagnosticSeverity::Error;
		});
	}
};
