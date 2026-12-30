// Copyright czm. All Rights Reserved.
#pragma once

#include "CoreMinimal.h"
#include "Core/HotUpdateTypes.h"

/** File integrity helpers, also used on worker threads. No UObject state is accessed. */
namespace HotUpdateIntegrity
{
	HOTUPDATE_API bool IsSafeRelativePath(const FString& Path);
	HOTUPDATE_API TArray<FHotUpdateFileInfo> GetFiles(const FHotUpdateContainerInfo& Container);
	HOTUPDATE_API FString GetContainerDirectory(const FString& Root, const FHotUpdateManifest& Manifest, const FHotUpdateContainerInfo& Container);
	HOTUPDATE_API bool VerifyFile(const FString& Path, const FHotUpdateFileInfo& File, FString& Error);
	HOTUPDATE_API bool ValidateManifest(const FHotUpdateManifest& Manifest, const FHotUpdateVersionInfo& BaseVersion,
		const TArray<FString>& RequiredContainers, bool bMinimal, FString& Error,
		const TMap<FString, TArray<FString>>* RequiredFiles = nullptr);
	HOTUPDATE_API bool VerifyManifest(const FHotUpdateManifest& Manifest, const FString& Root, FString& Error,
		TFunction<void(int32, int32)> Progress = nullptr);
}
