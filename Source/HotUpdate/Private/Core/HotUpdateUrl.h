// Copyright czm. All Rights Reserved.

#pragma once

#include "Containers/UnrealString.h"

namespace HotUpdateUrl
{
	FString GetDirectory(const FString& Url);
	FString ResolveManifest(const FString& LatestUrl, const FString& ManifestReference);
	FString GetContainerDirectory(const FString& ManifestDirectory, const FString& ManifestVersion,
		const FString& ContainerVersion, const FString& Platform);
}
