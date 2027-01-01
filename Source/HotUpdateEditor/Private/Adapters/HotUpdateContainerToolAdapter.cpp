// Copyright czm. All Rights Reserved.

#include "Adapters/HotUpdateContainerToolAdapter.h"
#include "Kismet/BlueprintFunctionLibrary.h"
#include "Core/HotUpdateFileUtils.h"
#include "HAL/FileManager.h"
#include "HotUpdateIoStoreBuilder.h"
#include "HotUpdatePackageHelper.h"
#include "Misc/Base64.h"
#include "Misc/Paths.h"

namespace HotUpdateContainerAdapter
{
	FHotUpdateContainerOptions FromLegacy(const FHotUpdateIoStoreConfig& Config)
	{
		FHotUpdateContainerOptions Options;
		Options.ContainerName = Config.ContainerName;
		Options.CompressionFormat = Config.CompressionFormat;
		Options.CompressionLevel = Config.CompressionLevel;
		Options.bEncryptIndex = Config.bEncryptIndex;
		Options.bEncryptContent = Config.bEncryptContent;
		Options.bRequiresLocalKey = !Config.EncryptionKey.IsEmpty() || Config.bEncryptIndex || Config.bEncryptContent;
		Options.Mode = Config.bUseIoStore ? EHotUpdateBuildContainerMode::IoStore : EHotUpdateBuildContainerMode::Pak;
		return Options;
	}

	bool IsValidName(const FString& Name)
	{
		return !Name.TrimStartAndEnd().IsEmpty() && !Name.Contains(TEXT("/")) && !Name.Contains(TEXT("\\"))
			&& Name != TEXT(".") && Name != TEXT("..") && !Name.Contains(TEXT(":")) && FPaths::ValidatePath(Name);
	}

	const TCHAR* ValidateOptions(const FHotUpdateContainerOptions& Options)
	{
		if (Options.Mode != EHotUpdateBuildContainerMode::Pak && Options.Mode != EHotUpdateBuildContainerMode::IoStore)
		{
			return TEXT("容器模式未解析或不支持");
		}
		const FString& Format = Options.CompressionFormat;
		if (Options.CompressionLevel < 0 || Options.CompressionLevel > 9
			|| (Format != TEXT("Oodle") && Format != TEXT("Zlib") && Format != TEXT("GZip") && Format != TEXT("None")))
		{
			return TEXT("容器压缩格式或级别无效");
		}
		// 旧请求允许留空，补丁和自定义包会在执行前派生名称。
		if (!Options.ContainerName.IsEmpty() && !IsValidName(Options.ContainerName))
		{
			return TEXT("容器名称无效");
		}
		return nullptr;
	}

	static const TCHAR* Convert(const FHotUpdateContainerOptions& Options, const FString& LocalKey,
		FHotUpdateIoStoreConfig& OutConfig)
	{
		if (const TCHAR* Error = ValidateOptions(Options))
		{
			return Error;
		}
		const bool bNeedsKey = Options.bRequiresLocalKey || Options.bEncryptIndex || Options.bEncryptContent;
		if (bNeedsKey && LocalKey.TrimStartAndEnd().IsEmpty())
		{
			return TEXT("本次任务缺少容器加密密钥");
		}

		FHotUpdateIoStoreConfig Config;
		Config.ContainerName = Options.ContainerName;
		Config.CompressionFormat = Options.CompressionFormat;
		Config.CompressionLevel = Options.CompressionLevel;
		Config.bEncryptIndex = Options.bEncryptIndex;
		Config.bEncryptContent = Options.bEncryptContent;
		Config.bUseIoStore = Options.Mode == EHotUpdateBuildContainerMode::IoStore;
		if (bNeedsKey)
		{
			Config.EncryptionKey = LocalKey;
		}
		OutConfig = MoveTemp(Config);
		return nullptr;
	}

	bool ToLegacy(const FHotUpdateContainerOptions& Options, const FString& LocalKey, FHotUpdateIoStoreConfig& OutConfig)
	{
		return Convert(Options, LocalKey, OutConfig) == nullptr;
	}
}

FHotUpdateContainerToolAdapter::FHotUpdateContainerToolAdapter(FString InLocalKey)
	: FHotUpdateContainerToolAdapter(MoveTemp(InLocalKey), [](const TArray<FString>& Paths, const FString& Output,
		const FHotUpdateIoStoreConfig& Config, const FString& CookedDir)
	{
		return FHotUpdateIoStoreBuilder().BuildIoStoreContainer(Paths, Output, Config, CookedDir);
	})
{
}

FHotUpdateContainerToolAdapter::FHotUpdateContainerToolAdapter(FString InLocalKey, FLegacyBuild InBuild)
	: LocalKey(MoveTemp(InLocalKey)), LegacyBuild(MoveTemp(InBuild))
{
}

FHotUpdateContainerToolResult FHotUpdateContainerToolAdapter::Build(const FHotUpdateContainerToolInput& Input)
{
	const auto Fail = [](const TCHAR* Message)
	{
		FHotUpdateContainerToolResult Failure;
		Failure.ErrorMessage = Message;
		return Failure;
	};
	FHotUpdateIoStoreConfig Config;
	if (const TCHAR* Error = HotUpdateContainerAdapter::Convert(Input.Options, LocalKey, Config))
	{
		return Fail(Error);
	}
	if (!LegacyBuild || Config.ContainerName.IsEmpty() || Input.OutputPath.TrimStartAndEnd().IsEmpty()
		|| Input.AssetPaths.IsEmpty() || Input.AssetPaths.ContainsByPredicate([](const FString& Path) { return Path.IsEmpty(); }))
	{
		return Fail(TEXT("缺少容器生成器、名称、输出路径或输入文件"));
	}
	const bool bHasPackages = Input.AssetPaths.ContainsByPredicate(&FHotUpdatePackageHelper::IsUAssetFile);
	if (bHasPackages && Input.CookedPlatformDir.TrimStartAndEnd().IsEmpty())
	{
		return Fail(TEXT("UE 资产缺少 Cooked 平台目录"));
	}
	if (!Config.EncryptionKey.IsEmpty())
	{
		TArray<uint8> Bytes;
		if ((!UHotUpdateFileUtils::HexToBytes(Config.EncryptionKey, Bytes) || Bytes.Num() != 32)
			&& (!FBase64::Decode(Config.EncryptionKey, Bytes) || Bytes.Num() != 32))
		{
			return Fail(TEXT("本次任务的容器加密密钥格式无效"));
		}
	}

	const FHotUpdateIoStoreResult Legacy = LegacyBuild(Input.AssetPaths, Input.OutputPath, Config, Input.CookedPlatformDir);
	if (!Legacy.bSuccess)
	{
		// 工具原始错误可能包含本机参数，不向 Core 转发。
		return Fail(TEXT("容器生成器执行失败"));
	}

	// 旧 UtocPath 在纯 Pak 时实际指向 .pak。只有非资产时，IoStore 也只产出 Pak。
	const bool bIoStore = Config.bUseIoStore && bHasPackages;
	const FString PakPath = Input.OutputPath + TEXT(".pak");
	if (Legacy.UtocPath != (bIoStore ? Input.OutputPath + TEXT(".utoc") : PakPath)
		|| Legacy.UcasPath != (bIoStore ? Input.OutputPath + TEXT(".ucas") : FString())
		|| Legacy.FileCount != Input.AssetPaths.Num())
	{
		return Fail(TEXT("容器生成器返回的文件记录与请求不符"));
	}
	FHotUpdateContainerToolResult Result;
	Result.Files.Add({ PakPath });
	if (bIoStore)
	{
		Result.Files.Add({ Legacy.UtocPath });
		Result.Files.Add({ Legacy.UcasPath });
	}
	for (FHotUpdateContainerToolFile& File : Result.Files)
	{
		File.Size = IFileManager::Get().FileSize(*File.Path);
		if (File.Size <= 0)
		{
			return Fail(TEXT("缺少容器文件或文件为空"));
		}
		Result.ContainerSize += File.Size;
	}
	if (Result.ContainerSize != Legacy.ContainerSize)
	{
		return Fail(TEXT("容器文件总大小与生成器结果不符"));
	}
	Result.FileCount = Legacy.FileCount;
	Result.bSuccess = true;
	return Result;
}
