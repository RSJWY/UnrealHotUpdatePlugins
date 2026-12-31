// Copyright czm. All Rights Reserved.

#include "Core/HotUpdateFileUtils.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "HotUpdate.h"
#include "HAL/PlatformFileManager.h"
#include "HAL/FileManager.h"
#include "Misc/SecureHash.h"
#include "Misc/FileHelper.h"
#include "Dom/JsonObject.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"

FString UHotUpdateFileUtils::CalculateFileHash(const FString& FilePath)
{
	TUniquePtr<FArchive> FileReader(IFileManager::Get().CreateFileReader(*FilePath));
	if (!FileReader)
	{
		return TEXT("");
	}

	constexpr int64 ChunkSize = 1024 * 1024; // 1MB per chunk
	TArray<uint8> Buffer;
	FSHA1 HashState;
	int64 TotalSize = FileReader->TotalSize();
	int64 Offset = 0;

	while (Offset < TotalSize)
	{
		int64 BytesToRead = FMath::Min(ChunkSize, TotalSize - Offset);
		Buffer.SetNumUninitialized(BytesToRead);
		FileReader->Serialize(Buffer.GetData(), BytesToRead);

		// 检查读取是否成功
		if (FileReader->IsError())
		{
			HU_LOG(nullptr, Error, TEXT("Failed to read file for hashing: %s (at offset %lld)"), *FilePath, Offset);
			return TEXT("");
		}

		HashState.Update(Buffer.GetData(), BytesToRead);
		Offset += BytesToRead;
	}

	HashState.Final();

	// 获取 Hash 值
	uint8 HashBytes[FSHA1::DigestSize];
	HashState.GetHash(HashBytes);

	// 转换为十六进制字符串
	return BytesToHex(HashBytes, FSHA1::DigestSize);
}

bool UHotUpdateFileUtils::EnsureDirectoryExists(const FString& DirectoryPath)
{
	IPlatformFile& PlatformFile = FPlatformFileManager::Get().GetPlatformFile();

	if (PlatformFile.DirectoryExists(*DirectoryPath))
	{
		return true;
	}

	return PlatformFile.CreateDirectoryTree(*DirectoryPath);
}

FString UHotUpdateFileUtils::BytesToHex(const uint8* Bytes, int32 Count)
{
	if (Bytes == nullptr || Count <= 0)
	{
		return TEXT("");
	}

	static const TCHAR HexDigits[] = TEXT("0123456789abcdef");

	FString Result;
	Result.Reserve(Count * 2);

	for (int32 i = 0; i < Count; i++)
	{
		Result.AppendChar(HexDigits[Bytes[i] >> 4]);
		Result.AppendChar(HexDigits[Bytes[i] & 0x0F]);
	}

	return Result;
}

bool UHotUpdateFileUtils::HexToBytes(const FString& HexString, TArray<uint8>& OutBytes)
{
	FString CleanHex = HexString;

	// 移除 0x 前缀
	if (CleanHex.StartsWith(TEXT("0x"), ESearchCase::IgnoreCase))
	{
		CleanHex = CleanHex.RightChop(2);
	}

	// 检查长度是否为偶数
	if (CleanHex.Len() % 2 != 0)
	{
		return false;
	}

	// 辅助函数：将十六进制字符转换为数值
	auto HexCharToValue = [](TCHAR C) -> int32 {
		if (C >= '0' && C <= '9') return C - '0';
		if (C >= 'a' && C <= 'f') return 10 + C - 'a';
		if (C >= 'A' && C <= 'F') return 10 + C - 'A';
		return -1;
	};

	int32 ByteCount = CleanHex.Len() / 2;
	OutBytes.SetNumUninitialized(ByteCount);

	for (int32 i = 0; i < ByteCount; i++)
	{
		int32 V1 = HexCharToValue(CleanHex[i * 2]);
		int32 V2 = HexCharToValue(CleanHex[i * 2 + 1]);
		if (V1 < 0 || V2 < 0)
		{
			OutBytes.Empty();
			return false;
		}
		OutBytes[i] = static_cast<uint8>((V1 << 4) | V2);
	}

	return true;
}

bool UHotUpdateFileUtils::IsEngineAsset(const FString& PackagePath)
{
	if (PackagePath.StartsWith(TEXT("/Engine/")))
	{
		return true;
	}

	FString Filename;
	return FPackageName::TryConvertLongPackageNameToFilename(PackagePath, Filename)
		&& FPaths::IsUnderDirectory(FPaths::ConvertRelativePathToFull(Filename), FPaths::ConvertRelativePathToFull(FPaths::EngineDir()));
}

bool UHotUpdateFileUtils::ParseManifestFromJson(const FString& JsonString, FHotUpdateManifest& OutManifest)
{
	OutManifest = FHotUpdateManifest();
	TSharedPtr<FJsonObject> JsonObject;
	TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(JsonString);

	if (!FJsonSerializer::Deserialize(Reader, JsonObject) || !JsonObject.IsValid())
	{
		HU_LOG(nullptr, Error, TEXT("Failed to parse manifest JSON"));
		return false;
	}

	// 解析 packageKind（整数→枚举：0=Base, 1=Patch）
	double PackageKindValue = 0;
	if (JsonObject->TryGetNumberField(TEXT("packageKind"), PackageKindValue))
	{
		OutManifest.PackageKind = static_cast<int32>(PackageKindValue) == 1
			? EHotUpdatePackageKind::Patch
			: EHotUpdatePackageKind::Base;
	}

	// 解析版本信息
	const TSharedPtr<FJsonObject>* VersionObject;
	if (JsonObject->TryGetObjectField(TEXT("version"), VersionObject))
	{
		(*VersionObject)->TryGetStringField(TEXT("version"), OutManifest.VersionInfo.VersionString);
		(*VersionObject)->TryGetStringField(TEXT("platform"), OutManifest.VersionInfo.Platform);
		(*VersionObject)->TryGetNumberField(TEXT("timestamp"), OutManifest.VersionInfo.Timestamp);

		// 从版本字符串解析整数版本号
		if (!OutManifest.VersionInfo.VersionString.IsEmpty())
		{
			FHotUpdateVersionInfo Parsed = FHotUpdateVersionInfo::FromString(OutManifest.VersionInfo.VersionString);
			OutManifest.VersionInfo.MajorVersion = Parsed.MajorVersion;
			OutManifest.VersionInfo.MinorVersion = Parsed.MinorVersion;
			OutManifest.VersionInfo.PatchVersion = Parsed.PatchVersion;
			OutManifest.VersionInfo.BuildNumber = Parsed.BuildNumber;
			OutManifest.VersionInfo.bIsValid = Parsed.bIsValid;
		}
	}

	JsonObject->TryGetStringField(TEXT("installId"), OutManifest.InstallId);

	// 解析基础版本号
	JsonObject->TryGetStringField(TEXT("baseVersion"), OutManifest.BaseVersion);

	// 解析 containers 数组
	const TArray<TSharedPtr<FJsonValue>>* ContainersArray;
	if (JsonObject->TryGetArrayField(TEXT("containers"), ContainersArray))
	{
		OutManifest.Containers.Empty();
		for (const TSharedPtr<FJsonValue>& ContainerValue : *ContainersArray)
		{
			TSharedPtr<FJsonObject> ContainerObject = ContainerValue->AsObject();
			if (!ContainerObject.IsValid()) continue;

			FHotUpdateContainerInfo Container;
			ContainerObject->TryGetStringField(TEXT("containerName"), Container.ContainerName);

			// IoStore 格式字段
			ContainerObject->TryGetStringField(TEXT("utocPath"), Container.UtocFile.Path);
			ContainerObject->TryGetNumberField(TEXT("utocSize"), Container.UtocFile.Size);
			ContainerObject->TryGetStringField(TEXT("utocHash"), Container.UtocFile.Hash);
			ContainerObject->TryGetStringField(TEXT("ucasPath"), Container.UcasFile.Path);
			ContainerObject->TryGetNumberField(TEXT("ucasSize"), Container.UcasFile.Size);
			ContainerObject->TryGetStringField(TEXT("ucasHash"), Container.UcasFile.Hash);

			// 传统 Pak 格式字段
			ContainerObject->TryGetStringField(TEXT("pakPath"), Container.PakFile.Path);
			ContainerObject->TryGetNumberField(TEXT("pakSize"), Container.PakFile.Size);
			ContainerObject->TryGetStringField(TEXT("pakHash"), Container.PakFile.Hash);

			const TArray<TSharedPtr<FJsonValue>>* AdditionalFiles = nullptr;
			if (ContainerObject->TryGetArrayField(TEXT("additionalFiles"), AdditionalFiles))
			{
				for (const TSharedPtr<FJsonValue>& Value : *AdditionalFiles)
				{
					const TSharedPtr<FJsonObject>* FileObject = nullptr;
					FHotUpdateFileInfo File;
					if (!Value->TryGetObject(FileObject)
						|| !(*FileObject)->TryGetStringField(TEXT("path"), File.Path)
						|| !(*FileObject)->TryGetNumberField(TEXT("size"), File.Size)
						|| !(*FileObject)->TryGetStringField(TEXT("hash"), File.Hash)
						|| File.Path.IsEmpty() || File.Size <= 0 || File.Hash.IsEmpty())
					{
						HU_LOG(nullptr, Error, TEXT("Invalid additional container file: %s"), *Container.ContainerName);
						return false;
					}
					Container.AdditionalFiles.Add(MoveTemp(File));
				}
			}

			// 解析容器类型（字符串格式：base_xxx / patch_xxx）
			FString ContainerTypeStr;
			if (ContainerObject->TryGetStringField(TEXT("containerType"), ContainerTypeStr))
			{
				if (ContainerTypeStr.StartsWith(TEXT("base")))
				{
					Container.ContainerType = EHotUpdateContainerType::Base;
				}
				else if (ContainerTypeStr.StartsWith(TEXT("patch")))
				{
					Container.ContainerType = EHotUpdateContainerType::Patch;
				}
			}

			ContainerObject->TryGetStringField(TEXT("originVersion"), Container.OriginVersion);
			OutManifest.Containers.Add(Container);
		}
	}

	HU_LOG(nullptr, Log, TEXT("Parsed manifest: version %s, %d containers"),
		*OutManifest.VersionInfo.VersionString,
		OutManifest.Containers.Num());

	return true;
}

bool UHotUpdateFileUtils::SaveManifestToFile(const FString& FilePath, const FHotUpdateManifest& Manifest)
{
	FString JsonString = ManifestToJsonString(Manifest);
	if (JsonString.IsEmpty()) return false;

	FString Directory = FPaths::GetPath(FilePath);
	EnsureDirectoryExists(Directory);

	return FFileHelper::SaveStringToFile(JsonString, *FilePath);
}

FString UHotUpdateFileUtils::ManifestToJsonString(const FHotUpdateManifest& Manifest)
{
	TSharedPtr<FJsonObject> JsonObject = MakeShareable(new FJsonObject());

	if (!Manifest.InstallId.IsEmpty()) JsonObject->SetStringField(TEXT("installId"), Manifest.InstallId);

	// packageKind（枚举→整数：Base=0, Patch=1）
	JsonObject->SetNumberField(TEXT("packageKind"),
		Manifest.PackageKind == EHotUpdatePackageKind::Patch ? 1 : 0);

	// 版本信息
	TSharedPtr<FJsonObject> VersionObject = MakeShareable(new FJsonObject());
	VersionObject->SetStringField(TEXT("version"), Manifest.VersionInfo.VersionString);
	VersionObject->SetStringField(TEXT("platform"), Manifest.VersionInfo.Platform);
	VersionObject->SetNumberField(TEXT("timestamp"), Manifest.VersionInfo.Timestamp);
	JsonObject->SetObjectField(TEXT("version"), VersionObject);

	// 基础版本号
	if (!Manifest.BaseVersion.IsEmpty())
	{
		JsonObject->SetStringField(TEXT("baseVersion"), Manifest.BaseVersion);
	}

	// containers 数组
	TArray<TSharedPtr<FJsonValue>> ContainersArray;
	for (const FHotUpdateContainerInfo& Container : Manifest.Containers)
	{
		TSharedPtr<FJsonObject> ContainerObject = MakeShareable(new FJsonObject());
		ContainerObject->SetStringField(TEXT("containerName"), Container.ContainerName);

		WriteContainerFilesToJson(*ContainerObject, Container);

		// 容器类型
		ContainerObject->SetStringField(TEXT("containerType"),
			Container.ContainerType == EHotUpdateContainerType::Base ? TEXT("base") : TEXT("patch"));

		ContainerObject->SetStringField(TEXT("originVersion"), Container.OriginVersion);

		ContainersArray.Add(MakeShareable(new FJsonValueObject(ContainerObject)));
	}
	JsonObject->SetArrayField(TEXT("containers"), ContainersArray);

	FString OutputString;
	TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&OutputString);
	FJsonSerializer::Serialize(JsonObject.ToSharedRef(), Writer);

	return OutputString;
}

void UHotUpdateFileUtils::WriteContainerFilesToJson(FJsonObject& Object, const FHotUpdateContainerInfo& Container)
{
	auto WriteFile = [&Object](const FString& Prefix, const FHotUpdateFileInfo& File)
	{
		if (!File.Path.IsEmpty())
		{
			Object.SetStringField(Prefix + TEXT("Path"), File.Path);
			Object.SetNumberField(Prefix + TEXT("Size"), File.Size);
			Object.SetStringField(Prefix + TEXT("Hash"), File.Hash);
		}
	};
	WriteFile(TEXT("utoc"), Container.UtocFile);
	WriteFile(TEXT("ucas"), Container.UcasFile);
	WriteFile(TEXT("pak"), Container.PakFile);

	if (!Container.AdditionalFiles.IsEmpty())
	{
		TArray<TSharedPtr<FJsonValue>> AdditionalFiles;
		for (const FHotUpdateFileInfo& File : Container.AdditionalFiles)
		{
			TSharedRef<FJsonObject> FileObject = MakeShared<FJsonObject>();
			FileObject->SetStringField(TEXT("path"), File.Path);
			FileObject->SetNumberField(TEXT("size"), File.Size);
			FileObject->SetStringField(TEXT("hash"), File.Hash);
			AdditionalFiles.Add(MakeShared<FJsonValueObject>(FileObject));
		}
		Object.SetArrayField(TEXT("additionalFiles"), AdditionalFiles);
	}
}
