// Copyright czm. All Rights Reserved.

#include "Core/HotUpdateUrl.h"
#include "Core/HotUpdateSettings.h"
#include "Misc/Paths.h"

FString HotUpdateUrl::GetDirectory(const FString& Url)
{
	// Query strings and fragments belong to the JSON request, not its directory.
	const int32 SuffixStart = Url.Find(TEXT("?"));
	FString UrlPath = SuffixStart == INDEX_NONE ? Url : Url.Left(SuffixStart);
	int32 FragmentStart;
	if (UrlPath.FindChar(TEXT('#'), FragmentStart))
	{
		UrlPath.LeftInline(FragmentStart);
	}

	const int32 SchemeEnd = UrlPath.Find(TEXT("://"));
	const int32 AuthorityStart = SchemeEnd + 3;
	if (SchemeEnd == INDEX_NONE || UrlPath.Len() <= AuthorityStart || UrlPath[AuthorityStart] == TEXT('/'))
	{
		return FString();
	}

	int32 LastSlash = INDEX_NONE;
	UrlPath.FindLastChar(TEXT('/'), LastSlash);
	return LastSlash < AuthorityStart ? UrlPath : UrlPath.Left(LastSlash);
}

FString HotUpdateUrl::ResolveManifest(const FString& LatestUrl, const FString& ManifestReference)
{
	FString Reference = ManifestReference.TrimStartAndEnd();
	FString UrlError;
	if (UHotUpdateSettings::ValidateUrl(Reference, UrlError))
	{
		return GetDirectory(Reference).IsEmpty() ? FString() : Reference;
	}

	// Both forms are relative to latest.json, including an optional leading slash.
	Reference.RemoveFromStart(TEXT("/"));
	if (Reference.IsEmpty() || Reference.StartsWith(TEXT("/")) || Reference.Contains(TEXT("://")))
	{
		return FString();
	}

	const FString Directory = GetDirectory(LatestUrl);
	return Directory.IsEmpty() ? FString() : Directory / Reference;
}

FString HotUpdateUrl::GetContainerDirectory(const FString& ManifestDirectory, const FString& ManifestVersion,
	const FString& ContainerVersion, const FString& Platform)
{
	if (!ContainerVersion.IsEmpty() && ContainerVersion != ManifestVersion)
	{
		// Older containers referenced by a chained release live in sibling version directories.
		const FString CurrentVersionSuffix = FString::Printf(TEXT("/%s/%s"), *ManifestVersion, *Platform);
		if (ManifestDirectory.EndsWith(CurrentVersionSuffix, ESearchCase::CaseSensitive))
		{
			return ManifestDirectory.LeftChop(CurrentVersionSuffix.Len()) / ContainerVersion / Platform;
		}
	}

	return ManifestDirectory;
}

#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateManifestUrlTest, "HotUpdate.ManifestUrl.Resolution",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateManifestUrlTest::RunTest(const FString& Parameters)
{
	const FString Root = TEXT("http://192.168.3.35/ProjectHotupdate/UnrealHotUpdate");
	const FString LatestUrl = Root / TEXT("latest.json?token=one/two");
	const FString ManifestPath = TEXT("1.1.1/Windows/manifest.json");
	const FString ManifestUrl = Root / ManifestPath;
	TestEqual(TEXT("Relative manifest"), HotUpdateUrl::ResolveManifest(LatestUrl, ManifestPath), ManifestUrl);
	TestEqual(TEXT("Relative manifest with a leading slash"),
		HotUpdateUrl::ResolveManifest(LatestUrl, FString(TEXT("/")) + ManifestPath), ManifestUrl);
	const FString AbsoluteUrl = TEXT("https://cdn.example.com/release/manifest.json");
	TestEqual(TEXT("Absolute manifest"), HotUpdateUrl::ResolveManifest(LatestUrl, AbsoluteUrl), AbsoluteUrl);
	TestTrue(TEXT("Empty manifest reference"), HotUpdateUrl::ResolveManifest(LatestUrl, TEXT("/")).IsEmpty());
	const FString ManifestDirectory = HotUpdateUrl::GetDirectory(ManifestUrl + TEXT("?token=one/two#fragment"));
	TestEqual(TEXT("Pak URL follows the manifest directory"),
		HotUpdateUrl::GetContainerDirectory(ManifestDirectory, TEXT("1.1.1"), TEXT("1.1.1"), TEXT("Windows")) / TEXT("Paks/Patch.pak"),
		Root / TEXT("1.1.1/Windows/Paks/Patch.pak"));
	TestEqual(TEXT("Chained container uses the sibling version directory"),
		HotUpdateUrl::GetContainerDirectory(ManifestDirectory, TEXT("1.1.1"), TEXT("1.1.0"), TEXT("Windows")),
		Root / TEXT("1.1.0/Windows"));
	return true;
}
#endif
