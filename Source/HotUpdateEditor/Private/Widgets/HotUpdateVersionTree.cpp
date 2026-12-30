// Copyright czm. All Rights Reserved.

#include "Widgets/HotUpdateVersionTree.h"
#include "Algo/Reverse.h"

FString FHotUpdateVersionTreeItem::GetKey() const
{
	return Version.IsValid()
		? TEXT("Base:") + FHotUpdateVersionTreeModel::MakeVersionKey(Version->VersionString, Version->Platform)
		: TEXT("Unresolved");
}

FString FHotUpdateVersionTreeModel::MakeVersionKey(const FString& VersionString, EHotUpdatePlatform Platform)
{
	return FString::Printf(TEXT("%d:%s"), static_cast<int32>(Platform), *VersionString);
}

void FHotUpdateVersionTreeModel::Rebuild(const TArray<FHotUpdateVersionSelectItem>& Versions)
{
	Roots.Reset();
	VisibleRoots.Reset();
	ItemsByVersion.Reset();
	BaseCount = 0;
	PatchCount = 0;
	for (const FHotUpdateVersionSelectItem& Version : Versions)
	{
		TSharedPtr<FHotUpdateVersionTreeItem> Item = MakeShared<FHotUpdateVersionTreeItem>();
		Item->Version = MakeShared<FHotUpdateVersionSelectItem>(Version);
		ItemsByVersion.Add(MakeVersionKey(Version.VersionString, Version.Platform), Item);
	}

	TSharedPtr<FHotUpdateVersionTreeItem> Unresolved;
	for (const auto& Pair : ItemsByVersion)
	{
		const TSharedPtr<FHotUpdateVersionTreeItem>& Item = Pair.Value;
		if (Item->Version->PackageKind == EHotUpdatePackageKind::Base)
		{
			Roots.Add(Item);
			++BaseCount;
			continue;
		}

		++PatchCount;
		const FHotUpdateVersionChain Chain = GetChain(Item->Version->VersionString, Item->Version->Platform);
		if (Chain.IsComplete() && !Chain.Versions.IsEmpty())
		{
			ItemsByVersion.FindChecked(MakeVersionKey(Chain.Versions[0], Item->Version->Platform))->Children.Add(Item);
		}
		else
		{
			if (!Unresolved.IsValid())
			{
				Unresolved = MakeShared<FHotUpdateVersionTreeItem>();
			}
			Unresolved->Children.Add(Item);
		}
	}

	const auto NewestFirst = [](const TSharedPtr<FHotUpdateVersionTreeItem>& A, const TSharedPtr<FHotUpdateVersionTreeItem>& B)
	{
		if (A->Version->CreatedTime != B->Version->CreatedTime)
		{
			return A->Version->CreatedTime > B->Version->CreatedTime;
		}
		if (A->Version->VersionString != B->Version->VersionString)
		{
			return A->Version->VersionString > B->Version->VersionString;
		}
		return A->Version->Platform < B->Version->Platform;
	};
	Roots.Sort(NewestFirst);
	if (Unresolved.IsValid())
	{
		Roots.Add(Unresolved);
	}
	for (const TSharedPtr<FHotUpdateVersionTreeItem>& Root : Roots)
	{
		Root->Children.Sort(NewestFirst);
	}
	ApplyFilter(FString());
}

void FHotUpdateVersionTreeModel::ApplyFilter(const FString& SearchText)
{
	const FString Query = SearchText.TrimStartAndEnd();
	VisibleRoots.Reset();
	VisibleVersionCount = 0;
	for (const TSharedPtr<FHotUpdateVersionTreeItem>& Root : Roots)
	{
		Root->VisibleChildren.Reset();
		const bool bRootMatches = Query.IsEmpty()
			|| (Root->Version.IsValid() && Root->Version->VersionString.Contains(Query));
		for (const TSharedPtr<FHotUpdateVersionTreeItem>& Child : Root->Children)
		{
			if (bRootMatches || Child->Version->VersionString.Contains(Query))
			{
				Root->VisibleChildren.Add(Child);
			}
		}
		if (bRootMatches || !Root->VisibleChildren.IsEmpty())
		{
			VisibleRoots.Add(Root);
			VisibleVersionCount += Root->VisibleChildren.Num() + (Root->Version.IsValid() ? 1 : 0);
		}
	}
}

FHotUpdateVersionChain FHotUpdateVersionTreeModel::GetChain(const FString& VersionString, EHotUpdatePlatform Platform) const
{
	FHotUpdateVersionChain Chain;
	TSet<FString> Visited;
	FString CurrentVersion = VersionString;
	while (true)
	{
		if (Visited.Contains(CurrentVersion))
		{
			Chain.bCycle = true;
			break;
		}
		Visited.Add(CurrentVersion);
		const TSharedPtr<FHotUpdateVersionTreeItem> Item = FindVersion(CurrentVersion, Platform);
		if (!Item.IsValid())
		{
			Chain.bMissingVersion = true;
			Chain.MissingVersion = CurrentVersion;
			break;
		}
		Chain.Versions.Add(CurrentVersion);
		if (Item->Version->PackageKind == EHotUpdatePackageKind::Base)
		{
			break;
		}
		CurrentVersion = Item->Version->BaseVersion;
	}
	Algo::Reverse(Chain.Versions);
	return Chain;
}

TArray<FString> FHotUpdateVersionTreeModel::GetDependentVersions(const FString& VersionString, EHotUpdatePlatform Platform) const
{
	TArray<FString> Dependents;
	for (const auto& Pair : ItemsByVersion)
	{
		const FHotUpdateVersionSelectItem& ItemVersion = *Pair.Value->Version;
		if (ItemVersion.Platform == Platform && ItemVersion.VersionString != VersionString
			&& GetChain(ItemVersion.VersionString, Platform).Versions.Contains(VersionString))
		{
			Dependents.Add(ItemVersion.VersionString);
		}
	}
	Dependents.Sort();
	return Dependents;
}

TArray<FString> FHotUpdateVersionTreeModel::GetVersionsToDelete(const FString& VersionString, EHotUpdatePlatform Platform, bool bIncludeDependents) const
{
	TArray<FString> Result;
	if (!FindVersion(VersionString, Platform).IsValid())
	{
		return Result;
	}
	Result.Add(VersionString);
	if (bIncludeDependents)
	{
		Result.Append(GetDependentVersions(VersionString, Platform));
	}
	return Result;
}

TSharedPtr<FHotUpdateVersionTreeItem> FHotUpdateVersionTreeModel::FindVersion(const FString& VersionString, EHotUpdatePlatform Platform) const
{
	return ItemsByVersion.FindRef(MakeVersionKey(VersionString, Platform));
}

bool FHotUpdateVersionTreeModel::IsVisible(const TSharedPtr<FHotUpdateVersionTreeItem>& Item) const
{
	for (const TSharedPtr<FHotUpdateVersionTreeItem>& Root : VisibleRoots)
	{
		if (Root == Item || Root->VisibleChildren.Contains(Item))
		{
			return true;
		}
	}
	return false;
}
