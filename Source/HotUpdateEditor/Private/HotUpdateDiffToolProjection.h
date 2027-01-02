// Copyright czm. All Rights Reserved.

#pragma once

#include "Diff/SnapshotDiff.h"
#include "HotUpdateEditorTypes.h"

namespace HotUpdateDiffTool
{
	/** 只投影四类值，不在 Editor 再次判断哈希、缺失原因或预览状态。 */
	inline FHotUpdateDiffReport Project(const FHotUpdateSnapshotDiff& Source)
	{
		FHotUpdateDiffReport Report;
		const auto Copy = [](const TArray<FHotUpdateSnapshotChange>& Items, EHotUpdateFileChangeType Type,
			TArray<FHotUpdateAssetDiff>& Out)
		{
			Out.Reserve(Items.Num());
			for (const auto& Item : Items)
			{
				auto& Row = Out.AddDefaulted_GetRef();
				Row.ChangeType = Type;
				Row.AssetPath = Item.Key;
				Row.OldHash = Item.OldHash;
				Row.NewHash = Item.NewHash;
				Row.OldSize = Item.OldSize;
				Row.NewSize = Item.NewSize;
			}
		};
		Copy(Source.Added, EHotUpdateFileChangeType::Added, Report.AddedAssets);
		Copy(Source.Modified, EHotUpdateFileChangeType::Modified, Report.ModifiedAssets);
		Copy(Source.Deleted, EHotUpdateFileChangeType::Deleted, Report.DeletedAssets);
		Copy(Source.Unchanged, EHotUpdateFileChangeType::Unchanged, Report.UnchangedAssets);
		return Report;
	}
}
