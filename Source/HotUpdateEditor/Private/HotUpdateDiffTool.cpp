// Copyright czm. All Rights Reserved.

#include "HotUpdateDiffTool.h"
#include "HotUpdateEditor.h"
#include "HotUpdateUtils.h"
#include "Misc/Paths.h"
#include "Snapshot/SourceSnapshotReader.h"

FHotUpdateDiffReport FHotUpdateDiffTool::CompareManifests(
	const FString& BaseManifestPath,
	const FString& TargetManifestPath) const
{
	UE_LOG(LogHotUpdateEditor, Log, TEXT("CompareManifests: Base='%s', Target='%s'"),
		*BaseManifestPath, *TargetManifestPath);

	FHotUpdateDiffReport Report;
	Report.BaseVersion = BaseManifestPath;
	Report.TargetVersion = TargetManifestPath;

	// 解析基础Manifest
	TMap<FString, FHotUpdateManifestEntry> BaseEntries;
	if (!ParseManifestFile(BaseManifestPath, BaseEntries, Report.BaseVersion))
	{
		UE_LOG(LogHotUpdateEditor, Error, TEXT("无法解析基础Manifest: %s"), *BaseManifestPath);
		return Report;
	}

	// 解析目标Manifest
	TMap<FString, FHotUpdateManifestEntry> TargetEntries;
	if (!ParseManifestFile(TargetManifestPath, TargetEntries, Report.TargetVersion))
	{
		UE_LOG(LogHotUpdateEditor, Error, TEXT("无法解析目标Manifest: %s"), *TargetManifestPath);
		return Report;
	}

	// 将 ManifestEntry 转换为 Hash/Size TMap 以使用公共差异计算函数
	TMap<FString, FString> BaseHashes;
	TMap<FString, int64> BaseSizes;
	TMap<FString, FString> TargetHashes;
	TMap<FString, int64> TargetSizes;
	TArray<FString> TargetPaths;

	for (const auto& Pair : BaseEntries)
	{
		BaseHashes.Add(Pair.Key, Pair.Value.FileHash);
		BaseSizes.Add(Pair.Key, Pair.Value.FileSize);
	}

	for (const auto& Pair : TargetEntries)
	{
		TargetHashes.Add(Pair.Key, Pair.Value.FileHash);
		TargetSizes.Add(Pair.Key, Pair.Value.FileSize);
		TargetPaths.Add(Pair.Key);
	}

	// 使用公共差异计算函数
	TArray<FString> ChangedAssets;
	HotUpdateUtils::CalculateAssetDiff(TargetPaths, TargetHashes, TargetSizes, BaseHashes, BaseSizes, ChangedAssets, Report);

	// 更新差异描述为友好格式（使用公共 FormatFileSize）
	for (FHotUpdateAssetDiff& Diff : Report.AddedAssets)
	{
		Diff.ChangeDescription = FString::Printf(TEXT("新增资源 (%s)"), *HotUpdateUtils::FormatFileSize(Diff.NewSize));
	}
	for (FHotUpdateAssetDiff& Diff : Report.DeletedAssets)
	{
		Diff.ChangeDescription = FString::Printf(TEXT("删除资源 (%s)"), *HotUpdateUtils::FormatFileSize(Diff.OldSize));
	}
	for (FHotUpdateAssetDiff& Diff : Report.ModifiedAssets)
	{
		int64 SizeDiff = Diff.NewSize - Diff.OldSize;
		FString SizeDiffStr = SizeDiff >= 0
			? FString::Printf(TEXT("+%s"), *HotUpdateUtils::FormatFileSize(SizeDiff))
			: FString::Printf(TEXT("-%s"), *HotUpdateUtils::FormatFileSize(-SizeDiff));
		Diff.ChangeDescription = FString::Printf(TEXT("已修改 (大小变化: %s)"), *SizeDiffStr);
	}

	UE_LOG(LogHotUpdateEditor, Log, TEXT("CompareManifests result: Added=%d, Modified=%d, Deleted=%d, Unchanged=%d (Base=%s, Target=%s)"),
		Report.AddedAssets.Num(), Report.ModifiedAssets.Num(), Report.DeletedAssets.Num(), Report.UnchangedAssets.Num(),
		*Report.BaseVersion, *Report.TargetVersion);

	return Report;
}


FName FHotUpdateDiffTool::GetAssetIconName(const FString& AssetPath)
{
	FString Extension = FPaths::GetExtension(AssetPath).ToLower();

	static TMap<FString, FName> ExtensionToIcon;
	if (ExtensionToIcon.Num() == 0)
	{
		ExtensionToIcon.Add(TEXT("uasset"), FName("ClassIcon.BlueprintCore"));
		ExtensionToIcon.Add(TEXT("umap"), FName("ClassIcon.World"));
		ExtensionToIcon.Add(TEXT("png"), FName("ClassIcon.Texture2D"));
		ExtensionToIcon.Add(TEXT("tga"), FName("ClassIcon.Texture2D"));
		ExtensionToIcon.Add(TEXT("jpg"), FName("ClassIcon.Texture2D"));
		ExtensionToIcon.Add(TEXT("wav"), FName("ClassIcon.SoundWave"));
		ExtensionToIcon.Add(TEXT("fbx"), FName("ClassIcon.StaticMesh"));
		ExtensionToIcon.Add(TEXT("obj"), FName("ClassIcon.StaticMesh"));
	}

	if (ExtensionToIcon.Contains(Extension))
	{
		return ExtensionToIcon[Extension];
	}

	return FName("ClassIcon.Object");
}

bool FHotUpdateDiffTool::ParseManifestFile(
	const FString& ManifestPath,
	TMap<FString, FHotUpdateManifestEntry>& OutEntries,
	FString& OutVersion)
{
	// 比较模式允许没有容器历史的旧清单。版本与条目必须取自同一次读取。
	const auto Read = FHotUpdateSourceSnapshotReader::Read(ManifestPath);
	OutEntries.Reset();
	for (const auto& Diagnostic : Read.Diagnostics)
	{
		const FString Detail = FString::Printf(TEXT("ParseManifestFile [%s] %s %s"),
			*Diagnostic.Code.ToString(), *Diagnostic.ResourceKey, *Diagnostic.Message);
		if (Diagnostic.Severity == EHotUpdateDiagnosticSeverity::Info)
		{
			UE_LOG(LogHotUpdateEditor, Log, TEXT("%s"), *Detail);
		}
		else if (Diagnostic.Severity == EHotUpdateDiagnosticSeverity::Warning)
		{
			UE_LOG(LogHotUpdateEditor, Warning, TEXT("%s"), *Detail);
		}
		else
		{
			UE_LOG(LogHotUpdateEditor, Error, TEXT("%s"), *Detail);
		}
	}
	if (!Read.bSuccess)
	{
		return false;
	}

	OutVersion = Read.Snapshot.Version.IsEmpty() ? ManifestPath : Read.Snapshot.Version;
	OutEntries.Reserve(Read.Snapshot.Entries.Num());
	for (const auto& Source : Read.Snapshot.Entries)
	{
		FHotUpdateManifestEntry& Entry = OutEntries.Add(Source.Key);
		Entry.FilePath = Source.Key;
		Entry.FileSize = Source.SourceBytes;
		Entry.FileHash = Source.SourceHash;
		if (const int32* ChunkId = Read.LegacyChunkIds.Find(Source.Key))
		{
			Entry.ChunkId = *ChunkId;
		}
	}
	return true;
}

FString FHotUpdateDiffTool::FindFileManifestPath(const FString& VersionDirectory)
{
	// 规范化目录路径
	FString NormalizedDir = VersionDirectory;
	FPaths::NormalizeDirectoryName(NormalizedDir);
	NormalizedDir.ReplaceInline(TEXT("\\"), TEXT("/"));

	// 查找顺序：各平台子目录（Windows 优先，保持已有目录结构的查找结果不变）→ 版本根目录
	// filemanifest.json 整体优先于 manifest.json
	const TArray<FString> PlatformDirs = {
		TEXT("Windows"),
		TEXT("Android"),
		TEXT("Android_ASTC"),
		TEXT("Android_ETC2"),
		TEXT("Android_DXT"),
		TEXT("IOS"),
		TEXT("Linux")
	};

	TArray<FString> SearchPaths;
	for (const FString& PlatformDir : PlatformDirs)
	{
		SearchPaths.Add(NormalizedDir / PlatformDir / TEXT("filemanifest.json"));
	}
	SearchPaths.Add(NormalizedDir / TEXT("filemanifest.json"));
	for (const FString& PlatformDir : PlatformDirs)
	{
		SearchPaths.Add(NormalizedDir / PlatformDir / TEXT("manifest.json"));
	}
	SearchPaths.Add(NormalizedDir / TEXT("manifest.json"));

	for (const FString& SearchPath : SearchPaths)
	{
		if (FPaths::FileExists(SearchPath))
		{
			UE_LOG(LogHotUpdateEditor, Log, TEXT("FindFileManifestPath: Found manifest at '%s'"), *SearchPath);
			return SearchPath;
		}
	}

	UE_LOG(LogHotUpdateEditor, Warning, TEXT("FindFileManifestPath: No manifest found in '%s'"), *NormalizedDir);
	return TEXT("");
}
