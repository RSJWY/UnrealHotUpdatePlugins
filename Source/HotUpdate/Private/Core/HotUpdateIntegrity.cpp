// Copyright czm. All Rights Reserved.
#include "Core/HotUpdateIntegrity.h"
#include "Core/HotUpdateFileUtils.h"
#include "HAL/FileManager.h"
#include "Misc/Paths.h"

bool HotUpdateIntegrity::IsSafeRelativePath(const FString& Path)
{
	if (Path.IsEmpty() || !FPaths::IsRelative(Path) || Path.Contains(TEXT(":"))) return false;
	FString Normalized = Path.Replace(TEXT("\\"), TEXT("/"));
	TArray<FString> Parts;
	Normalized.ParseIntoArray(Parts, TEXT("/"), false);
	for (const FString& Part : Parts)
	{
		if (Part.IsEmpty() || Part == TEXT("..") || Part == TEXT(".")) return false;
	}
	return Parts.Num() > 0;
}

TArray<FHotUpdateFileInfo> HotUpdateIntegrity::GetFiles(const FHotUpdateContainerInfo& Container)
{
	TArray<FHotUpdateFileInfo> Files;
	for (const FHotUpdateFileInfo* File : { &Container.PakFile, &Container.UtocFile, &Container.UcasFile })
	{
		if (!File->Path.IsEmpty()) Files.Add(*File);
	}
	Files.Append(Container.AdditionalFiles);
	return Files;
}

FString HotUpdateIntegrity::GetContainerDirectory(const FString& Root, const FHotUpdateManifest& Manifest, const FHotUpdateContainerInfo& Container)
{
	return Root / (Container.Version.IsEmpty() ? Manifest.VersionInfo.ToString() : Container.Version);
}

bool HotUpdateIntegrity::VerifyFile(const FString& Path, const FHotUpdateFileInfo& File, FString& Error)
{
	if (!IsSafeRelativePath(File.Path) || File.Size <= 0 || File.Hash.IsEmpty())
	{
		Error = TEXT("文件清单缺少有效路径、大小或哈希: ") + File.Path;
		return false;
	}
	if (IFileManager::Get().FileSize(*Path) != File.Size)
	{
		Error = TEXT("文件缺失或大小不符: ") + File.Path;
		return false;
	}
	const FString Hash = UHotUpdateFileUtils::CalculateFileHash(Path);
	if (Hash.IsEmpty() || !Hash.Equals(File.Hash, ESearchCase::IgnoreCase))
	{
		Error = TEXT("文件哈希不符: ") + File.Path;
		return false;
	}
	return true;
}

bool HotUpdateIntegrity::ValidateManifest(const FHotUpdateManifest& Manifest, const FHotUpdateVersionInfo& BaseVersion,
	const TArray<FString>& RequiredContainers, bool bMinimal, FString& Error,
	const TMap<FString, TArray<FString>>* RequiredFiles)
{
	if (!BaseVersion.bIsValid || !Manifest.VersionInfo.bIsValid || Manifest.VersionInfo < BaseVersion
		|| Manifest.VersionInfo.Platform != BaseVersion.Platform || Manifest.BaseVersion != BaseVersion.ToString())
	{
		Error = TEXT("资源清单与当前首包版本或平台不兼容，请重新发布完整清单。");
		return false;
	}
	TSet<FString> Names, Paths;
	for (const FHotUpdateContainerInfo& Container : Manifest.Containers)
	{
		const FString Version = Container.Version.IsEmpty() ? Manifest.VersionInfo.ToString() : Container.Version;
		if (Container.ContainerName.IsEmpty() || Names.Contains(Container.ContainerName)
			|| !FHotUpdateVersionInfo::FromString(Version).bIsValid || Container.PakFile.Path.IsEmpty()
			|| (Container.UtocFile.Path.IsEmpty() != Container.UcasFile.Path.IsEmpty())
			|| (!Container.UtocFile.Path.IsEmpty() &&
				(FPaths::ChangeExtension(Container.PakFile.Path, TEXT("utoc")) != Container.UtocFile.Path
				|| FPaths::ChangeExtension(Container.PakFile.Path, TEXT("ucas")) != Container.UcasFile.Path)))
		{
			Error = TEXT("容器清单不完整或重复: ") + Container.ContainerName;
			return false;
		}
		Names.Add(Container.ContainerName);
		for (const FHotUpdateFileInfo& File : GetFiles(Container))
		{
			const FString Key = (Version / File.Path).ToLower();
			if (!IsSafeRelativePath(File.Path) || File.Size <= 0 || File.Hash.Len() != 40 || Paths.Contains(Key))
			{
				Error = TEXT("文件清单无效或路径重复: ") + File.Path;
				return false;
			}
			Paths.Add(Key);
		}
	}
	if (bMinimal && RequiredContainers.IsEmpty())
	{
		Error = TEXT("最小包缺少必要资源描述，请重新构建首包。");
		return false;
	}
	for (const FString& Required : RequiredContainers)
	{
		if (RequiredFiles)
		{
			const TArray<FString>* Expected = RequiredFiles->Find(Required);
			const FHotUpdateContainerInfo* Container = Manifest.Containers.FindByPredicate([&](const FHotUpdateContainerInfo& Item) { return Item.ContainerName == Required; });
			if (!Expected || Expected->IsEmpty() || !Container)
			{
				Error = TEXT("缺少必要容器文件描述: ") + Required;
				return false;
			}
			const TArray<FHotUpdateFileInfo> Files = GetFiles(*Container);
			for (const FString& Path : *Expected)
			{
				if (!Files.ContainsByPredicate([&](const FHotUpdateFileInfo& File) { return File.Path == Path; }))
				{
					Error = TEXT("清单未完整声明必要容器文件: ") + Path;
					return false;
				}
			}
		}
		if (!Names.Contains(Required))
		{
			Error = TEXT("清单缺少最小包必要容器: ") + Required;
			return false;
		}
	}
	return true;
}

bool HotUpdateIntegrity::VerifyManifest(const FHotUpdateManifest& Manifest, const FString& Root, FString& Error,
	TFunction<void(int32, int32)> Progress)
{
	int32 Total = 0, Completed = 0;
	for (const FHotUpdateContainerInfo& Container : Manifest.Containers) Total += GetFiles(Container).Num();
	if (Progress) Progress(0, Total);
	for (const FHotUpdateContainerInfo& Container : Manifest.Containers)
	{
		const FString Directory = GetContainerDirectory(Root, Manifest, Container);
		for (const FHotUpdateFileInfo& File : GetFiles(Container))
		{
			if (!VerifyFile(Directory / File.Path, File, Error)) return false;
			if (Progress) Progress(++Completed, Total);
		}
	}
	return true;
}
