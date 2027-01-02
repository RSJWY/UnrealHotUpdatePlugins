// Copyright czm. All Rights Reserved.

#include "Assets/SourcePaths.h"
#include "Misc/PackageName.h"
#include "Misc/PathViews.h"
#include "Misc/Paths.h"

namespace HotUpdateSnapshot
{
	bool NormalizePackage(FString& Name)
	{
		FPaths::NormalizeFilename(Name);
		// IsValidLongPackageName 会查询活动挂载点，这里只需要它的纯文本校验。
		return FPackageName::IsValidTextForLongPackageName(Name) && Name.Find(TEXT("/"), ESearchCase::CaseSensitive,
			ESearchDir::FromStart, 1) != INDEX_NONE;
	}

	static bool HasUnsafeComponent(const FString& Path)
	{
		// 不先折叠 ..，避免越出挂载根后又返回；不按点号拆分 UFS 文件名。
		return Path.Contains(TEXT("/../")) || Path.EndsWith(TEXT("/.."))
			|| Path.Contains(TEXT("/./")) || Path.EndsWith(TEXT("/."))
			|| Path.Contains(TEXT("\r")) || Path.Contains(TEXT("\n"));
	}

	bool NormalizeDirectory(FString& Name)
	{
		FPaths::NormalizeDirectoryName(Name);
		return Name.Len() > 1 && Name.StartsWith(TEXT("/")) && !Name.Contains(TEXT("//"))
			&& !Name.Contains(TEXT(":")) && !HasUnsafeComponent(Name);
	}

	static bool IsAbsoluteSource(const FString& Path)
	{
		const bool bDrive = Path.Len() >= 3 && FChar::IsAlpha(Path[0]) && Path[1] == ':' && Path[2] == '/';
		const int32 Start = bDrive ? 2 : Path.StartsWith(TEXT("//")) ? 1 : 0;
		return (bDrive || Path.StartsWith(TEXT("/"))) && !HasUnsafeComponent(Path)
			&& Path.Find(TEXT(":"), ESearchCase::CaseSensitive, ESearchDir::FromStart, Start) == INDEX_NONE
			&& Path.Find(TEXT("//"), ESearchCase::CaseSensitive, ESearchDir::FromStart, Start) == INDEX_NONE;
	}

	FName FSourcePaths::Initialize(const TMap<FString, FString>& Mounts, FString& ProblemRoot)
	{
		for (const auto& Pair : Mounts)
		{
			FString Root = Pair.Key;
			FString Directory = Pair.Value;
			FPaths::NormalizeDirectoryName(Directory);
			if (!NormalizeDirectory(Root) || !IsAbsoluteSource(Directory))
			{
				ProblemRoot = TEXT("Mount");
				return TEXT("UnmappedPath");
			}
			if (const FString* Existing = Roots.Find(Root))
			{
				if (!Existing->Equals(Directory, ESearchCase::CaseSensitive))
				{
					ProblemRoot = Root;
					return TEXT("MountConflict");
				}
			}
			else
			{
				Roots.Add(MoveTemp(Root), MoveTemp(Directory));
			}
		}
		return NAME_None;
	}

	FName FSourcePaths::Project(FHotUpdateSourceEntry& Entry) const
	{
		FPaths::NormalizeFilename(Entry.LocalSourcePath);
		if (!IsAbsoluteSource(Entry.LocalSourcePath) || Entry.LocalSourcePath.EndsWith(TEXT("/")))
		{
			return TEXT("UnmappedPath");
		}
		const FString* Root = nullptr;
		FStringView Relative;
		for (const auto& Pair : Roots)
		{
			FStringView Candidate;
			if (FPathViews::TryMakeChildPathRelativeTo(Entry.LocalSourcePath, Pair.Value, Candidate))
			{
				if (Root)
				{
					return TEXT("MountConflict");
				}
				Root = &Pair.Key;
				Relative = Candidate;
			}
		}
		if (!Root || Relative.IsEmpty())
		{
			return TEXT("UnmappedPath");
		}
		const FString Extension = FPaths::GetExtension(Entry.LocalSourcePath).ToLower();
		const bool bPackage = FPackageName::IsPackageExtension(*Extension) || FPackageName::IsTextPackageExtension(*Extension);
		if (Entry.Kind == EHotUpdateSourceKind::Package)
		{
			// 冻结的长包名决定大小写，文件的挂载点、去掉包头扩展名后的相对路径必须与之吻合。
			if (!bPackage || !NormalizePackage(Entry.Key)
				|| Entry.Key != (*Root / FString(Relative.LeftChop(Extension.Len() + 1))))
			{
				return TEXT("UnmappedPath");
			}
		}
		else
		{
			// 对应 FilePathToContentMountPath：只接受项目 Content，不把插件或引擎文件变成 UFS。
			if (*Root != TEXT("/Game") || bPackage || Extension == TEXT("uexp") || Extension == TEXT("ubulk")
				|| Extension == TEXT("uptnl"))
			{
				return TEXT("UnmappedPath");
			}
			Entry.Key = TEXT("/Game/") + FString(Relative);
		}
		return NAME_None;
	}
}
