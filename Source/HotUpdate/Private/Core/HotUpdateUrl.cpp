// Copyright czm. All Rights Reserved.

#include "Core/HotUpdateUrl.h"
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

FString HotUpdateUrl::GetManifestUrl(const FString& LatestUrl, const FString& Version, const FString& Platform)
{
	const FString Root = GetDirectory(LatestUrl);
	return Root.IsEmpty() ? FString() : Root / Version / Platform / TEXT("manifest.json");
}

FString HotUpdateUrl::GetContainerDirectory(const FString& ReleaseRoot, const FString& OriginVersion, const FString& Platform)
{
	return ReleaseRoot.IsEmpty() || OriginVersion.IsEmpty() || Platform.IsEmpty()
		? FString() : ReleaseRoot / OriginVersion / Platform;
}

#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHotUpdateManifestUrlTest, "HotUpdate.ManifestUrl.Resolution",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FHotUpdateManifestUrlTest::RunTest(const FString& Parameters)
{
	const FString Root = TEXT("http://192.168.3.35/ProjectHotupdate/UnrealHotUpdate");
	const FString LatestUrl = Root / TEXT("latest.json?token=one/two");
	TestEqual(TEXT("Version-only latest entry"), HotUpdateUrl::GetManifestUrl(LatestUrl, TEXT("1.1.1"), TEXT("Windows")),
		Root / TEXT("1.1.1/Windows/manifest.json"));
	TestEqual(TEXT("Current container uses its explicit origin"),
		HotUpdateUrl::GetContainerDirectory(Root, TEXT("1.1.1"), TEXT("Windows")) / TEXT("Paks/Patch.pak"),
		Root / TEXT("1.1.1/Windows/Paks/Patch.pak"));
	TestEqual(TEXT("Historical container uses its explicit origin"),
		HotUpdateUrl::GetContainerDirectory(Root, TEXT("1.1.0"), TEXT("Windows")),
		Root / TEXT("1.1.0/Windows"));
	TestTrue(TEXT("Missing origin is rejected"), HotUpdateUrl::GetContainerDirectory(Root, TEXT(""), TEXT("Windows")).IsEmpty());
	return true;
}
#endif
