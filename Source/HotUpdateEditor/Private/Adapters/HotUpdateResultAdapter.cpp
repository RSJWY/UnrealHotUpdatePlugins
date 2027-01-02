// Copyright czm. All Rights Reserved.

#include "Adapters/HotUpdateBuildAdapter.h"

namespace HotUpdateBuildAdapter
{
	// 旧结果只有一个消息槽。先保留首条阻断错误，不用末尾的普通提示覆盖它。
	static bool MapStatus(const FHotUpdateBuildOutcome& Outcome, EHotUpdateBuildKind Expected, FString& Message)
	{
		if (Outcome.Kind != Expected)
		{
			Message = TEXT("构建结果与旧入口类型不符");
			return false;
		}
		for (const FHotUpdateDiagnostic& Diagnostic : Outcome.Diagnostics)
		{
			if (Diagnostic.Severity == EHotUpdateDiagnosticSeverity::Error)
			{
				Message = Diagnostic.Message.IsEmpty() ? Diagnostic.Code.ToString() : Diagnostic.Message;
				return false;
			}
		}
		switch (Outcome.Status)
		{
		case EHotUpdateBuildStatus::Succeeded:
			return true;
		case EHotUpdateBuildStatus::NoChanges:
			Message = TEXT("没有发现资源变更");
			return true;
		case EHotUpdateBuildStatus::Cancelled:
			Message = TEXT("构建已取消");
			return false;
		case EHotUpdateBuildStatus::Blocked:
			Message = TEXT("构建已阻止");
			return false;
		default:
			Message = TEXT("构建失败");
			return false;
		}
	}

	FHotUpdateBaseVersionBuildResult ToBaseResult(const FHotUpdateBuildOutcome& Outcome)
	{
		FHotUpdateBaseVersionBuildResult Result;
		Result.bSuccess = MapStatus(Outcome, EHotUpdateBuildKind::Base, Result.ErrorMessage);
		if (Outcome.Kind != EHotUpdateBuildKind::Base)
		{
			return Result;
		}
		if (Outcome.Platform < EHotUpdateBuildPlatform::Windows || Outcome.Platform > EHotUpdateBuildPlatform::Linux)
		{
			Result.bSuccess = false;
			if (Result.ErrorMessage.IsEmpty())
			{
				Result.ErrorMessage = TEXT("首包结果中的平台无效");
			}
			return Result;
		}
		Result.Platform = static_cast<EHotUpdatePlatform>(Outcome.Platform);
		Result.VersionString = Outcome.TargetVersion;
		Result.bNoChanges = Result.bSuccess && Outcome.Status == EHotUpdateBuildStatus::NoChanges;
		Result.ExecutablePath = Outcome.Artifacts.ExecutablePath;
		Result.OutputDirectory = Outcome.Artifacts.OutputDirectory;
		Result.ResourceHashPath = Outcome.Artifacts.FileManifestPath;
		return Result;
	}

	static void CopyChanges(const TArray<FHotUpdateBuildChange>& Changes, EHotUpdateFileChangeType Type,
		TArray<FHotUpdateAssetDiff>& Out)
	{
		Out.Reserve(Changes.Num());
		for (const FHotUpdateBuildChange& Change : Changes)
		{
			FHotUpdateAssetDiff& Item = Out.AddDefaulted_GetRef();
			Item.ChangeType = Type;
			Item.AssetPath = Change.AssetPath;
			Item.OldSize = Change.OldSize;
			Item.NewSize = Change.NewSize;
			Item.OldHash = Change.OldHash;
			Item.NewHash = Change.NewHash;
			Item.ChangeDescription = Change.ChangeDescription;
		}
	}

	FHotUpdatePatchPackageResult ToPatchResult(const FHotUpdateBuildOutcome& Outcome)
	{
		FHotUpdatePatchPackageResult Result;
		Result.bSuccess = MapStatus(Outcome, EHotUpdateBuildKind::Patch, Result.ErrorMessage);
		Result.bNoChanges = Result.bSuccess && Outcome.Status == EHotUpdateBuildStatus::NoChanges;
		if (Outcome.Kind != EHotUpdateBuildKind::Patch)
		{
			return Result;
		}
		Result.PatchVersion = Outcome.TargetVersion;
		Result.BaseVersion = Outcome.ParentVersion;
		Result.OutputDirectory = Outcome.Artifacts.OutputDirectory;
		Result.PatchUtocPath = Outcome.Artifacts.PrimaryContainerPath;
		Result.PatchUcasPath = Outcome.Artifacts.DataContainerPath;
		Result.ManifestFilePath = Outcome.Artifacts.ManifestPath;
		Result.PatchSize = Outcome.Artifacts.ContainerSize;
		Result.ChangedAssetCount = Outcome.Artifacts.AssetCount;
		Result.DiffReport.BaseVersion = Outcome.Diff.BaseVersion;
		Result.DiffReport.TargetVersion = Outcome.Diff.TargetVersion;
		CopyChanges(Outcome.Diff.Added, EHotUpdateFileChangeType::Added, Result.DiffReport.AddedAssets);
		CopyChanges(Outcome.Diff.Modified, EHotUpdateFileChangeType::Modified, Result.DiffReport.ModifiedAssets);
		CopyChanges(Outcome.Diff.Deleted, EHotUpdateFileChangeType::Deleted, Result.DiffReport.DeletedAssets);
		CopyChanges(Outcome.Diff.Unchanged, EHotUpdateFileChangeType::Unchanged, Result.DiffReport.UnchangedAssets);
		return Result;
	}

	FHotUpdateCustomPackageResult ToCustomResult(const FHotUpdateBuildOutcome& Outcome)
	{
		FHotUpdateCustomPackageResult Result;
		Result.bSuccess = MapStatus(Outcome, EHotUpdateBuildKind::Custom, Result.ErrorMessage);
		Result.bNoChanges = Result.bSuccess && Outcome.Status == EHotUpdateBuildStatus::NoChanges;
		if (Outcome.Kind != EHotUpdateBuildKind::Custom)
		{
			return Result;
		}
		Result.PatchVersion = Outcome.TargetVersion;
		Result.OutputDirectory = Outcome.Artifacts.OutputDirectory;
		Result.PatchUtocPath = Outcome.Artifacts.PrimaryContainerPath;
		Result.ManifestFilePath = Outcome.Artifacts.ManifestPath;
		Result.PatchSize = Outcome.Artifacts.ContainerSize;
		Result.AssetCount = Outcome.Artifacts.AssetCount;
		return Result;
	}
}
