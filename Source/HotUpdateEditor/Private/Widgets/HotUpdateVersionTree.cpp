// Copyright czm. All Rights Reserved.

#include "Widgets/HotUpdateVersionTree.h"
#include "Algo/Reverse.h"

FString FHotUpdateVersionTreeItem::GetKey() const
{
	return Version.IsValid() ? TEXT("Base:") + Version->VersionString : TEXT("Unresolved");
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
		ItemsByVersion.Add(Version.VersionString, Item);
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
		const FHotUpdateVersionChain Chain = GetChain(Pair.Key);
		if (Chain.IsComplete() && !Chain.Versions.IsEmpty())
		{
			ItemsByVersion.FindChecked(Chain.Versions[0])->Children.Add(Item);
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
		return A->Version->VersionString > B->Version->VersionString;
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

FHotUpdateVersionChain FHotUpdateVersionTreeModel::GetChain(const FString& VersionString) const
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
		const TSharedPtr<FHotUpdateVersionTreeItem> Item = FindVersion(CurrentVersion);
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

TSharedPtr<FHotUpdateVersionTreeItem> FHotUpdateVersionTreeModel::FindVersion(const FString& VersionString) const
{
	return ItemsByVersion.FindRef(VersionString);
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
