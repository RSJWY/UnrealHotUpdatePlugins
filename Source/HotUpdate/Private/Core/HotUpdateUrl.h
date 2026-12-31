// Copyright czm. All Rights Reserved.

#pragma once

#include "Containers/UnrealString.h"

namespace HotUpdateUrl
{
	FString GetDirectory(const FString& Url);
	FString GetManifestUrl(const FString& LatestUrl, const FString& Version, const FString& Platform);
	FString GetContainerDirectory(const FString& ReleaseRoot, const FString& OriginVersion, const FString& Platform);
}
