// Copyright czm. All Rights Reserved.

#include "Core/HotUpdateVersionStorage.h"
#include "Core/HotUpdateFileUtils.h"
#include "HotUpdate.h"
#include "Misc/FileHelper.h"
#include "HAL/PlatformFileManager.h"
#include "HAL/FileManager.h"
#include "Dom/JsonObject.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Misc/ScopeLock.h"
#include "Misc/Paths.h"

void FHotUpdateVersionStorage::Initialize(const FString& InStoragePath)
{
	StoragePath = InStoragePath;

	// 确保存储目录存在
	UHotUpdateFileUtils::EnsureDirectoryExists(StoragePath);
}

bool FHotUpdateVersionStorage::LoadLocalVersion(FHotUpdateVersionInfo& OutVersion)
{
	FHotUpdateManifest Installed;
	if (LoadLocalManifest(Installed)) { OutVersion = Installed.VersionInfo; return true; }
	FString VersionFilePath = GetVersionFilePath();

	if (!IFileManager::Get().FileExists(*VersionFilePath))
	{
		UE_LOG(LogHotUpdate, Log, TEXT("Version file not found: %s"), *VersionFilePath);
		OutVersion = FHotUpdateVersionInfo();
		return false;
	}

	FString JsonString;
	if (!FFileHelper::LoadFileToString(JsonString, *VersionFilePath))
	{
		UE_LOG(LogHotUpdate, Warning, TEXT("Failed to read version file: %s"), *VersionFilePath);
		return false;
	}

	// 解析 JSON
	TSharedPtr<FJsonObject> JsonObject;
	TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(JsonString);

	if (!FJsonSerializer::Deserialize(Reader, JsonObject) || !JsonObject.IsValid())
	{
		UE_LOG(LogHotUpdate, Warning, TEXT("Failed to parse version file JSON"));
		return false;
	}

	// 解析版本信息
	JsonObject->TryGetNumberField(TEXT("majorVersion"), OutVersion.MajorVersion);
	JsonObject->TryGetNumberField(TEXT("minorVersion"), OutVersion.MinorVersion);
	JsonObject->TryGetNumberField(TEXT("patchVersion"), OutVersion.PatchVersion);
	JsonObject->TryGetNumberField(TEXT("buildNumber"), OutVersion.BuildNumber);
	JsonObject->TryGetStringField(TEXT("versionString"), OutVersion.VersionString);
	JsonObject->TryGetStringField(TEXT("platform"), OutVersion.Platform);
	JsonObject->TryGetNumberField(TEXT("timestamp"), OutVersion.Timestamp);
	OutVersion.bIsValid = true;

	UE_LOG(LogHotUpdate, Log, TEXT("Loaded local version: %s"), *OutVersion.ToString());
	return true;
}

bool FHotUpdateVersionStorage::SaveLocalVersion(const FHotUpdateVersionInfo& Version)
{
	FString VersionFilePath = GetVersionFilePath();
	FString TempFilePath = VersionFilePath + TEXT(".tmp");

	// 确保目录存在
	UHotUpdateFileUtils::EnsureDirectoryExists(FPaths::GetPath(VersionFilePath));

	// 构建 JSON
	TSharedPtr<FJsonObject> JsonObject = MakeShareable(new FJsonObject);
	JsonObject->SetNumberField(TEXT("majorVersion"), Version.MajorVersion);
	JsonObject->SetNumberField(TEXT("minorVersion"), Version.MinorVersion);
	JsonObject->SetNumberField(TEXT("patchVersion"), Version.PatchVersion);
	JsonObject->SetNumberField(TEXT("buildNumber"), Version.BuildNumber);
	JsonObject->SetStringField(TEXT("versionString"), Version.VersionString);
	JsonObject->SetStringField(TEXT("platform"), Version.Platform);
	JsonObject->SetNumberField(TEXT("timestamp"), Version.Timestamp);

	// 序列化
	FString JsonString;
	TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&JsonString);
	FJsonSerializer::Serialize(JsonObject.ToSharedRef(), Writer);

	// 先写入临时文件
	if (!FFileHelper::SaveStringToFile(JsonString, *TempFilePath))
	{
		UE_LOG(LogHotUpdate, Error, TEXT("Failed to save temp version file: %s"), *TempFilePath);
		return false;
	}

	// 原子重命名（替换目标文件）
	IPlatformFile& PlatformFile = FPlatformFileManager::Get().GetPlatformFile();
	if (PlatformFile.FileExists(*VersionFilePath))
	{
		PlatformFile.DeleteFile(*VersionFilePath);
	}
	if (!PlatformFile.MoveFile(*VersionFilePath, *TempFilePath))
	{
		UE_LOG(LogHotUpdate, Error, TEXT("Failed to rename temp file to: %s"), *VersionFilePath);
		PlatformFile.DeleteFile(*TempFilePath);
		return false;
	}

	UE_LOG(LogHotUpdate, Log, TEXT("Saved local version: %s"), *Version.ToString());
	return true;
}

bool FHotUpdateVersionStorage::LoadLocalManifest(FHotUpdateManifest& OutManifest)
{
	const TArray<FString> Records = GetInstallationRecords();
	// A committed record is authoritative; never mix it with the legacy version.json.
	FString ManifestPath = Records.IsEmpty() ? GetManifestFilePath() : Records[0];

	if (!IFileManager::Get().FileExists(*ManifestPath))
	{
		UE_LOG(LogHotUpdate, Verbose, TEXT("Local manifest not found: %s"), *ManifestPath);
		return false;
	}

	FString JsonString;
	if (!FFileHelper::LoadFileToString(JsonString, *ManifestPath))
	{
		UE_LOG(LogHotUpdate, Warning, TEXT("Failed to read local manifest: %s"), *ManifestPath);
		return false;
	}

	if (!UHotUpdateFileUtils::ParseManifestFromJson(JsonString, OutManifest))
	{
		UE_LOG(LogHotUpdate, Warning, TEXT("Failed to parse local manifest"));
		return false;
	}

	UE_LOG(LogHotUpdate, Log, TEXT("Loaded local manifest: version %s, %d containers"),
		*OutManifest.VersionInfo.ToString(), OutManifest.Containers.Num());
	return true;
}

bool FHotUpdateVersionStorage::SaveLocalManifest(const FHotUpdateManifest& Manifest)
{
	FString ManifestPath = GetManifestFilePath();
	FString TempFilePath = ManifestPath + TEXT(".tmp");

	// 先写入临时文件
	if (!UHotUpdateFileUtils::SaveManifestToFile(TempFilePath, Manifest))
	{
		UE_LOG(LogHotUpdate, Error, TEXT("Failed to save temp manifest: %s"), *TempFilePath);
		return false;
	}

	// 原子重命名（替换目标文件）
	IPlatformFile& PlatformFile = FPlatformFileManager::Get().GetPlatformFile();
	if (PlatformFile.FileExists(*ManifestPath))
	{
		PlatformFile.DeleteFile(*ManifestPath);
	}
	if (!PlatformFile.MoveFile(*ManifestPath, *TempFilePath))
	{
		UE_LOG(LogHotUpdate, Error, TEXT("Failed to rename temp manifest to: %s"), *ManifestPath);
		PlatformFile.DeleteFile(*TempFilePath);
		return false;
	}

	UE_LOG(LogHotUpdate, Log, TEXT("Saved local manifest: %s"), *ManifestPath);
	return true;
}
TArray<FString> FHotUpdateVersionStorage::GetInstallationRecords() const
{
	TArray<FString> Files;
	IFileManager::Get().FindFiles(Files, *(StoragePath / TEXT("Records/*.json")), true, false);
	Files.Sort([](const FString& A, const FString& B) { return A > B; });
	for (FString& File : Files) File = StoragePath / TEXT("Records") / File;
	return Files;
}

FString FHotUpdateVersionStorage::GetInstallationRoot(const FHotUpdateManifest& Manifest) const
{
	return Manifest.InstallId.IsEmpty() ? StoragePath : StoragePath / TEXT("Installs") / Manifest.InstallId;
}

bool FHotUpdateVersionStorage::CommitInstallation(const FHotUpdateManifest& Manifest)
{
	static FCriticalSection CommitMutex;
	FScopeLock Lock(&CommitMutex);
	FGuid Id;
	if (!FGuid::ParseExact(Manifest.InstallId, EGuidFormats::Digits, Id)) return false;
	const TArray<FString> Records = GetInstallationRecords();
	const int64 Previous = Records.IsEmpty() ? 0 : FCString::Atoi64(*FPaths::GetCleanFilename(Records[0]).Left(19));
	const int64 Sequence = FMath::Max(FDateTime::UtcNow().GetTicks(), Previous + 1);
	const FString Record = StoragePath / TEXT("Records") / FString::Printf(TEXT("%019lld_%s.json"),
		Sequence, *FGuid::NewGuid().ToString(EGuidFormats::Digits));
	const FString Temp = Record + TEXT(".tmp");
	if (!UHotUpdateFileUtils::SaveManifestToFile(Temp, Manifest)) return false;
	// Destination never exists. A crash leaves either a complete record or an ignored .tmp.
	if (!IPlatformFile::GetPlatformPhysical().MoveFile(*Record, *Temp)) return false;
	return true;
}
