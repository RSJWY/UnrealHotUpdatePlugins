// Copyright czm. All Rights Reserved.

#include "HotUpdateReleaseOrganizer.h"
#include "Core/HotUpdateFileUtils.h"
#include "Core/HotUpdateIntegrity.h"
#include "HotUpdateUtils.h"
#include "HotUpdateVersionManager.h"
#include "Dom/JsonObject.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Serialization/JsonSerializer.h"

namespace
{
	FHotUpdateReleaseOrganizeResult MakeOrganizeError(const FString& Message)
	{
		FHotUpdateReleaseOrganizeResult Result;
		Result.ErrorMessage = Message;
		return Result;
	}
}

FHotUpdateReleaseOrganizeResult FHotUpdateReleaseOrganizer::Organize(const FHotUpdateReleaseOrganizeConfig& Config)
{
	if (Config.TargetVersion.VersionString.IsEmpty() || Config.OutputDirectory.IsEmpty())
	{
		return MakeOrganizeError(TEXT("目标版本和输出目录不能为空"));
	}
	const FString TargetManifestPath = FPaths::GetPath(Config.TargetVersion.FileManifestPath) / TEXT("manifest.json");
	FString ManifestJson;
	FHotUpdateManifest Manifest;
	if (!FFileHelper::LoadFileToString(ManifestJson, *TargetManifestPath)
		|| !UHotUpdateFileUtils::ParseManifestFromJson(ManifestJson, Manifest))
	{
		return MakeOrganizeError(TEXT("无法读取目标版本 manifest：") + TargetManifestPath);
	}
	if (Manifest.VersionInfo.ToString() != Config.TargetVersion.VersionString || !Manifest.InstallId.IsEmpty())
	{
		return MakeOrganizeError(TEXT("目标 manifest 的版本或安装标识无效"));
	}
	const FString RuntimePlatform = HotUpdateUtils::GetPlatformString(Config.TargetVersion.Platform);
	FHotUpdateVersionInfo BaseIdentity = FHotUpdateVersionInfo::FromString(Manifest.BaseVersion);
	BaseIdentity.Platform = RuntimePlatform;
	FString ValidationError;
	if (Manifest.VersionInfo.Platform != RuntimePlatform
		|| !HotUpdateIntegrity::ValidateManifest(Manifest, BaseIdentity, {}, false, ValidationError))
	{
		return MakeOrganizeError(TEXT("目标 manifest 校验失败：") + ValidationError);
	}

	const FString OutputRoot = FPaths::ConvertRelativePathToFull(Config.OutputDirectory);
	IFileManager& FileManager = IFileManager::Get();
	if (FileManager.DirectoryExists(*OutputRoot))
	{
		TArray<FString> ExistingFiles, ExistingDirectories;
		FileManager.FindFiles(ExistingFiles, *(OutputRoot / TEXT("*")), true, false);
		FileManager.FindFiles(ExistingDirectories, *(OutputRoot / TEXT("*")), false, true);
		if (!ExistingFiles.IsEmpty() || !ExistingDirectories.IsEmpty())
		{
			return MakeOrganizeError(TEXT("输出目录必须为空，工具不会清空或覆盖非空目录：") + OutputRoot);
		}
	}
	if (!FileManager.MakeDirectory(*OutputRoot, true))
	{
		return MakeOrganizeError(TEXT("无法创建输出目录：") + OutputRoot);
	}

	FHotUpdateVersionManager VersionManager;
	TMap<FString, FString> SourceDirectories;
	TSet<FString> WrittenFiles;
	FHotUpdateReleaseOrganizeResult Result;
	Result.bSuccess = true;
	Result.OutputDirectory = OutputRoot;
	const bool bOnline = Config.Layout == EHotUpdateReleaseLayout::Online;

	for (const FHotUpdateContainerInfo& Container : Manifest.Containers)
	{
		if (Container.OriginVersion.IsEmpty()) return MakeOrganizeError(TEXT("容器缺少 originVersion：") + Container.ContainerName);
		if (!SourceDirectories.Contains(Container.OriginVersion))
		{
			FString SourceDirectory;
			if (Config.ResolveSourceDirectory)
			{
				SourceDirectory = Config.ResolveSourceDirectory(Container.OriginVersion);
			}
			else
			{
				const FHotUpdateEditorVersionInfo SourceVersion = VersionManager.GetVersionInfo(Container.OriginVersion, Config.TargetVersion.Platform);
				if (!SourceVersion.VersionString.IsEmpty() && !SourceVersion.FileManifestPath.IsEmpty()) SourceDirectory = FPaths::GetPath(SourceVersion.FileManifestPath);
			}
			if (SourceDirectory.IsEmpty())
			{
				return MakeOrganizeError(TEXT("找不到来源版本目录：") + Container.OriginVersion);
			}
			SourceDirectories.Add(Container.OriginVersion, SourceDirectory);
		}
		const FString& SourceDirectory = SourceDirectories[Container.OriginVersion];
		for (const FHotUpdateFileInfo& File : HotUpdateIntegrity::GetFiles(Container))
		{
			const FString SourcePath = SourceDirectory / File.Path;
			FString VerifyError;
			if (!HotUpdateIntegrity::VerifyFile(SourcePath, File, VerifyError))
			{
				return MakeOrganizeError(FString::Printf(TEXT("来源文件校验失败 [%s/%s]：%s"), *Container.OriginVersion, *File.Path, *VerifyError));
			}
			const FString RelativeDestination = bOnline
				? Container.OriginVersion / RuntimePlatform / File.Path
				: Container.OriginVersion / File.Path;
			const FString DestinationKey = RelativeDestination.ToLower();
			if (WrittenFiles.Contains(DestinationKey)) continue;
			const FString DestinationPath = OutputRoot / RelativeDestination;
			if (!FileManager.MakeDirectory(*FPaths::GetPath(DestinationPath), true)
				|| FileManager.Copy(*DestinationPath, *SourcePath) != COPY_OK)
			{
				return MakeOrganizeError(TEXT("复制整理文件失败：") + DestinationPath);
			}
			if (!HotUpdateIntegrity::VerifyFile(DestinationPath, File, VerifyError))
			{
				return MakeOrganizeError(TEXT("整理后的文件校验失败：") + DestinationPath);
			}
			WrittenFiles.Add(DestinationKey);
			++Result.FileCount;
			Result.TotalBytes += File.Size;
		}
	}

	const FString OutputManifestPath = bOnline
		? OutputRoot / Manifest.VersionInfo.ToString() / RuntimePlatform / TEXT("manifest.json")
		: OutputRoot / TEXT("manifest.json");
	if (!UHotUpdateFileUtils::SaveManifestToFile(OutputManifestPath, Manifest))
	{
		return MakeOrganizeError(TEXT("无法写入整理后的 manifest：") + OutputManifestPath);
	}
	FString WrittenJson;
	FHotUpdateManifest WrittenManifest;
	if (!FFileHelper::LoadFileToString(WrittenJson, *OutputManifestPath)
		|| !UHotUpdateFileUtils::ParseManifestFromJson(WrittenJson, WrittenManifest)
		|| WrittenManifest.Containers.Num() != Manifest.Containers.Num())
	{
		return MakeOrganizeError(TEXT("整理后的 manifest 回读校验失败"));
	}

	if (bOnline)
	{
		TSharedRef<FJsonObject> Latest = MakeShared<FJsonObject>();
		Latest->SetStringField(TEXT("version"), Manifest.VersionInfo.ToString());
		if (Config.bAllowRollback) Latest->SetBoolField(TEXT("allowRollback"), true);
		FString LatestJson;
		TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&LatestJson);
		FJsonSerializer::Serialize(Latest, Writer);
		if (!FFileHelper::SaveStringToFile(LatestJson, *(OutputRoot / TEXT("latest.json")), FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
		{
			return MakeOrganizeError(TEXT("无法写入 latest.json"));
		}
	}
	return Result;
}
