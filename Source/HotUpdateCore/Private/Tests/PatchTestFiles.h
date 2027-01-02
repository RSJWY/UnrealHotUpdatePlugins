// Copyright czm. All Rights Reserved.

#pragma once

#if WITH_DEV_AUTOMATION_TESTS

#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Guid.h"
#include "Misc/Paths.h"

namespace HotUpdateBaselineTests
{
	inline FString Row(const TCHAR* Version, const TCHAR* Parent, int32 Platform = 0, const FString& Path = {})
	{
		return FString::Printf(TEXT(R"({"versionString":"%s","packageKind":%d,"baseVersion":"%s","platform":%d,
			"fileManifestPath":"%s","utocPath":"","createdTime":"2026-01-01T00:00:00Z","assetCount":1,"packageSize":5})"),
			Version, *Parent ? 1 : 0, Parent, Platform, *Path.ReplaceCharWithEscapedChar());
	}

	inline FString Registry(const FString& Rows)
	{
		return TEXT("{\"versions\":[") + Rows + TEXT("]}");
	}

	// 只清理本次 GUID 下由 Save 登记的文件和空目录，绝不递归清空已有目录。
	struct FTestDirectory
	{
		explicit FTestDirectory(const FString& Parent)
			: Root(FPaths::ConvertRelativePathToFull(Parent / FGuid::NewGuid().ToString(EGuidFormats::Digits)))
			, bOwned(!Parent.IsEmpty() && !FPaths::DirectoryExists(Root) && IFileManager::Get().MakeDirectory(*Root, true))
		{
		}

		FTestDirectory(const FTestDirectory&) = delete;
		FTestDirectory& operator=(const FTestDirectory&) = delete;

		const FString Root;
		const bool bOwned;
		TArray<FString> Written;

		bool Save(const FString& Path, const FString& Text)
		{
			if (!bOwned || !FPaths::IsUnderDirectory(Path, Root)
				|| !IFileManager::Get().MakeDirectory(*FPaths::GetPath(Path), true))
			{
				return false;
			}
			Written.AddUnique(Path);
			return FFileHelper::SaveStringToFile(Text, *Path, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
		}

		~FTestDirectory()
		{
			auto& Files = IFileManager::Get();
			for (const auto& Path : Written)
			{
				Files.Delete(*Path);
				FString Dir = FPaths::GetPath(Path);
				while (Dir != Root && FPaths::IsUnderDirectory(Dir, Root) && Files.DeleteDirectory(*Dir))
				{
					Dir = FPaths::GetPath(Dir);
				}
			}
			if (bOwned)
			{
				Files.DeleteDirectory(*Root);
			}
		}
	};
}

#endif
