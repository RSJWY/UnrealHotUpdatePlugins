// Copyright czm. All Rights Reserved.

#include "HotUpdateIoStoreBuilder.h"
#include "HotUpdateEditor.h"
#include "HotUpdatePackageHelper.h"
#include "HotUpdateUtils.h"
#include "Core/HotUpdateFileUtils.h"
#include "HAL/PlatformProcess.h"
#include "Misc/Base64.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/App.h"
#include "Misc/PackageName.h"
#include "Misc/ScopeExit.h"

FHotUpdateIoStoreBuilder::FHotUpdateIoStoreBuilder()
	: bIsBuilding(false)
	, bIsCancelled(false)
{
}

FHotUpdateIoStoreResult FHotUpdateIoStoreBuilder::BuildIoStoreContainer(
	const TArray<FString>& AssetPaths,
	const FString& OutputPath,
	const FHotUpdateIoStoreConfig& Config,
	const FString& CookedPlatformDir)
{
	UE_LOG(LogHotUpdateEditor, Log, TEXT("BuildIoStoreContainer (同步) 开始调用"));
	UE_LOG(LogHotUpdateEditor, Log, TEXT("  输出路径: %s"), *OutputPath);
	UE_LOG(LogHotUpdateEditor, Log, TEXT("  资源文件数: %d"), AssetPaths.Num());
	UE_LOG(LogHotUpdateEditor, Log, TEXT("  CookedPlatformDir: %s"), CookedPlatformDir.IsEmpty() ? TEXT("(未提供)") : *CookedPlatformDir);

	FHotUpdateIoStoreResult Result;
	if (AssetPaths.IsEmpty())
	{
		Result.ErrorMessage = TEXT("没有资源文件可打包");
		return Result;
	}

	// 验证配置
	FString ErrorMessage;
	if (!ValidateConfig(Config, ErrorMessage))
	{
		UE_LOG(LogHotUpdateEditor, Error, TEXT("配置验证失败: %s"), *ErrorMessage);
		Result.bSuccess = false;
		Result.ErrorMessage = ErrorMessage;
		return Result;
	}

	bIsCancelled = false;

	// 执行构建
	bool bSuccess = CreateIoStoreWithUnrealPak(AssetPaths, OutputPath, Config, CookedPlatformDir, Result);

	Result.bSuccess = bSuccess;
	Result.FileCount = AssetPaths.Num();

	bIsBuilding = false;

	return Result;
}

void FHotUpdateIoStoreBuilder::CancelBuild()
{
	bIsCancelled = true;
}

FHotUpdateIoStoreProgress FHotUpdateIoStoreBuilder::GetCurrentProgress() const
{
	FScopeLock Lock(&ProgressCriticalSection);
	return CurrentProgress;
}

bool FHotUpdateIoStoreBuilder::ValidateConfig(const FHotUpdateIoStoreConfig& Config, FString& OutErrorMessage)
{
	if (Config.ContainerName.IsEmpty() || !FPaths::ValidatePath(Config.ContainerName)
		|| FPaths::GetCleanFilename(Config.ContainerName) != Config.ContainerName
		|| Config.ContainerName == TEXT(".") || Config.ContainerName == TEXT(".."))
	{
		OutErrorMessage = TEXT("容器名称必须是有效的文件名");
		return false;
	}

	if (Config.CompressionFormat != TEXT("Oodle") &&
		Config.CompressionFormat != TEXT("Zlib") &&
		Config.CompressionFormat != TEXT("GZip") &&
		Config.CompressionFormat != TEXT("None"))
	{
		OutErrorMessage = FString::Printf(TEXT("不支持的压缩格式: %s"), *Config.CompressionFormat);
		return false;
	}

	return true;
}

bool FHotUpdateIoStoreBuilder::CreateIoStoreWithUnrealPak(
	const TArray<FString>& AssetPaths,
	const FString& OutputPath,
	const FHotUpdateIoStoreConfig& Config,
	const FString& CookedPlatformDir,
	FHotUpdateIoStoreResult& OutResult)
{
	UE_LOG(LogHotUpdateEditor, Log, TEXT("开始创建 IoStore/Pak 容器: %s"), *OutputPath);
	UE_LOG(LogHotUpdateEditor, Log, TEXT("  使用 IoStore 格式: %s"), Config.bUseIoStore ? TEXT("true") : TEXT("false"));

	// 1. 查找 UnrealPak 工具
	FString UnrealPakPath = FindUnrealPakPath(OutResult.ErrorMessage);
	if (UnrealPakPath.IsEmpty())
	{
		return false;
	}

	TArray<FString> PakAssets;
	TArray<FString> IoStoreAssets;
	for (const FString& AssetPath : AssetPaths)
	{
		if (Config.bUseIoStore && FHotUpdatePackageHelper::IsUAssetFile(AssetPath))
		{
			IoStoreAssets.Add(AssetPath);
		}
		else
		{
			PakAssets.Add(AssetPath);
		}
	}
	const bool bBuildIoStore = !IoStoreAssets.IsEmpty();
	const FString TempDir = FPaths::ConvertRelativePathToFull(HotUpdateUtils::GetIoStoreTempRootDir()
		/ FGuid::NewGuid().ToString(EGuidFormats::Digits));
	if (!PrepareTempDirectory(TempDir, OutResult.ErrorMessage))
	{
		return false;
	}
	ON_SCOPE_EXIT { CleanupTempDirectory(TempDir); };

	const FString PakResponse = TempDir / TEXT("PakList.txt");
	int32 ValidFileCount = 0;
	int64 TotalSize = 0;
	if (!GenerateResponseFile(PakAssets, PakResponse, Config, CookedPlatformDir,
		false, ValidFileCount, TotalSize, OutResult.ErrorMessage))
	{
		return false;
	}

	FString CryptoKeyPath;
	if (!Config.EncryptionKey.IsEmpty())
	{
		CryptoKeyPath = GenerateCryptoKeyFile(TempDir, Config);
		if (CryptoKeyPath.IsEmpty())
		{
			OutResult.ErrorMessage = TEXT("无法生成 UnrealPak 密钥配置");
			return false;
		}
	}

	const FString TempOutput = TempDir / Config.ContainerName;
	if (bBuildIoStore)
	{
		const FString CookDir = FPaths::ConvertRelativePathToFull(CookedPlatformDir);
		const FString MetadataDir = CookDir / FApp::GetProjectName() / TEXT("Metadata");
		const FString PackageStore = MetadataDir / TEXT("packagestore.manifest");
		const FString ScriptObjects = MetadataDir / TEXT("scriptobjects.bin");
		if (!FPaths::FileExists(PackageStore) || !FPaths::FileExists(ScriptObjects))
		{
			OutResult.ErrorMessage = FString::Printf(TEXT("缺少 IoStore Cook 元数据，请取消跳过 Cook 后重试: %s"), *MetadataDir);
			return false;
		}

		const FString IoStoreResponse = TempDir / TEXT("IoStoreList.txt");
		int32 IoStoreFileCount = 0;
		int64 IoStoreSize = 0;
		if (!GenerateResponseFile(IoStoreAssets, IoStoreResponse, Config, CookDir,
			true, IoStoreFileCount, IoStoreSize, OutResult.ErrorMessage))
		{
			return false;
		}
		TotalSize += IoStoreSize;

		const FString CommandsPath = TempDir / TEXT("IoStoreCommands.txt");
		const FString Command = FString::Printf(TEXT("-Output=\"%s.utoc\" -ContainerName=\"%s\" -ResponseFile=\"%s\""),
			*TempOutput, *Config.ContainerName, *IoStoreResponse);
		if (!FFileHelper::SaveStringToFile(Command, *CommandsPath))
		{
			OutResult.ErrorMessage = TEXT("无法写入 IoStore 命令文件");
			return false;
		}

		// 补丁客户端沿用首包的 global 容器，构建时生成的 global 文件留在临时目录。
		const FString Project = FPaths::ConvertRelativePathToFull(FPaths::GetProjectFilePath());
		const FString Global = TempDir / TEXT("BaseMetadata") / TEXT("global.utoc");
		if (!IFileManager::Get().MakeDirectory(*FPaths::GetPath(Global), true))
		{
			OutResult.ErrorMessage = TEXT("无法创建临时 IoStore 元数据目录");
			return false;
		}
		FString Args = FString::Printf(TEXT("\"%s\" -CreateGlobalContainer=\"%s\" -CookedDirectory=\"%s\" -Commands=\"%s\" -PackageStoreManifest=\"%s\" -ScriptObjects=\"%s\" -TargetPlatform=%s -unattended"),
			*Project, *Global, *CookDir, *CommandsPath, *PackageStore, *ScriptObjects, *FPaths::GetCleanFilename(CookDir));
		if (Config.CompressionFormat != TEXT("None"))
		{
			Args += FString::Printf(TEXT(" -CompressionFormats=%s -CompressionLevel=%d"), *Config.CompressionFormat, Config.CompressionLevel);
		}
		if (!CryptoKeyPath.IsEmpty())
		{
			Args += FString::Printf(TEXT(" -cryptokeys=\"%s\""), *CryptoKeyPath);
		}
		if (!ExecuteUnrealPak(UnrealPakPath, Args, OutResult.ErrorMessage))
		{
			return false;
		}
	}

	UpdateProgress(TEXT("创建容器"), TEXT(""), 0, 1, 0, TotalSize);
	if (!ExecuteUnrealPak(UnrealPakPath, BuildUnrealPakCommandLine(TempOutput, PakResponse, CryptoKeyPath, Config), OutResult.ErrorMessage))
	{
		return false;
	}

	TArray<FString> Extensions = { TEXT(".pak") };
	if (bBuildIoStore)
	{
		Extensions.Insert(TEXT(".ucas"), 0);
		Extensions.Insert(TEXT(".utoc"), 0);
	}
	IFileManager& Files = IFileManager::Get();
	for (const FString& Extension : Extensions)
	{
		const int64 Size = Files.FileSize(*(TempOutput + Extension));
		if (Size <= 0)
		{
			OutResult.ErrorMessage = FString::Printf(TEXT("UnrealPak 未生成有效文件: %s%s"), *TempOutput, *Extension);
			return false;
		}
		OutResult.ContainerSize += Size;
	}
	if (!PrepareOutputDirectory(OutputPath, OutResult.ErrorMessage))
	{
		return false;
	}
	for (const FString& Extension : Extensions)
	{
		if (!Files.Move(*(OutputPath + Extension), *(TempOutput + Extension)))
		{
			OutResult.ErrorMessage = FString::Printf(TEXT("无法发布容器文件: %s%s"), *OutputPath, *Extension);
			return false;
		}
	}
	if (!bBuildIoStore)
	{
		Files.Delete(*(OutputPath + TEXT(".utoc")));
		Files.Delete(*(OutputPath + TEXT(".ucas")));
	}
	OutResult.UtocPath = OutputPath + (bBuildIoStore ? TEXT(".utoc") : TEXT(".pak"));
	if (bBuildIoStore)
	{
		OutResult.UcasPath = OutputPath + TEXT(".ucas");
	}

	UE_LOG(LogHotUpdateEditor, Log, TEXT("容器创建完成，总大小: %lld 字节"), OutResult.ContainerSize);
	UpdateProgress(TEXT("完成"), TEXT(""), 1, 1, TotalSize, TotalSize);

	return true;
}

FString FHotUpdateIoStoreBuilder::FindUnrealPakPath(FString& OutErrorMessage)
{
	FString EngineDir = FPaths::EngineDir();
	#if PLATFORM_WINDOWS
	FString UnrealPakPath = FPaths::Combine(EngineDir, TEXT("Binaries/Win64/UnrealPak.exe"));
#elif PLATFORM_MAC
	FString UnrealPakPath = FPaths::Combine(EngineDir, TEXT("Binaries/Mac/UnrealPak"));
#elif PLATFORM_LINUX
	FString UnrealPakPath = FPaths::Combine(EngineDir, TEXT("Binaries/Linux/UnrealPak"));
#else
	FString UnrealPakPath = FPaths::Combine(EngineDir, TEXT("Binaries/Win64/UnrealPak.exe"));
#endif

	if (!FPaths::FileExists(UnrealPakPath))
	{
		UE_LOG(LogHotUpdateEditor, Error, TEXT("找不到 UnrealPak 工具: %s"), *UnrealPakPath);
		OutErrorMessage = TEXT("找不到 UnrealPak 工具");
		return TEXT("");
	}

	return UnrealPakPath;
}

bool FHotUpdateIoStoreBuilder::PrepareTempDirectory(
	const FString& TempDir,
	FString& OutErrorMessage)
{
	IPlatformFile& PlatformFile = IPlatformFile::GetPlatformPhysical();

	if (!PlatformFile.CreateDirectoryTree(*TempDir))
	{
		UE_LOG(LogHotUpdateEditor, Error, TEXT("无法创建临时目录: %s"), *TempDir);
		OutErrorMessage = TEXT("无法创建临时目录");
		return false;
	}

	return true;
}

bool FHotUpdateIoStoreBuilder::GenerateResponseFile(
	const TArray<FString>& AssetPaths,
	const FString& ResponseFilePath,
	const FHotUpdateIoStoreConfig& Config,
	const FString& CookedPlatformDir,
	bool bIoStoreResponse,
	int32& OutValidFileCount,
	int64& OutTotalSize,
	FString& OutErrorMessage)
{
	IPlatformFile& PlatformFile = IPlatformFile::GetPlatformPhysical();
	FString FileFlags;
	if (Config.CompressionFormat != TEXT("None"))
	{
		FileFlags += TEXT(" -compress");
	}
	if (!Config.EncryptionKey.IsEmpty() && (Config.bEncryptContent || (bIoStoreResponse && Config.bEncryptIndex)))
	{
		FileFlags += TEXT(" -encrypt");
	}

		// 预估响应内容大小，预分配内存提升性能
		// 每个资产条目约 200 字节（路径 + 压缩标记），配套文件可能增加 3 倍
		constexpr int32 EstimatedBytesPerAsset = 200;
		constexpr int32 EstimatedBytesPerCompanion = 60;
		int32 EstimatedSize = AssetPaths.Num() * (EstimatedBytesPerAsset + EstimatedBytesPerCompanion * 3);
		FString ResponseContent;
		ResponseContent.Reserve(EstimatedSize);

		OutValidFileCount = 0;
		OutTotalSize = 0;

	int32 TotalAssets = AssetPaths.Num();
	UpdateProgress(TEXT("准备资源"), TEXT(""), 0, TotalAssets, 0, 0);

	// 如果 CookedPlatformDir 为空，输出警告（UE 资产可能缺少配套文件）
	if (CookedPlatformDir.IsEmpty())
	{
		UE_LOG(LogHotUpdateEditor, Warning, TEXT("CookedPlatformDir 未提供，UE 资产可能缺少 .uexp/.ubulk 配套文件"));
	}

	int32 Index = 0;
	for (const FString& AssetPath : AssetPaths)
	{
		if (bIsCancelled)
		{
			OutErrorMessage = TEXT("构建已取消");
			return false;
		}

		// 使用 HotUpdatePackageHelper::IsUAssetFile 区分 UE 资产和 Non-asset 文件
		bool bIsUAsset = FHotUpdatePackageHelper::IsUAssetFile(AssetPath);

		FString DiskPath;

		if (bIsUAsset && !CookedPlatformDir.IsEmpty())
		{
			// UE 资产：从 Cooked 目录获取（包含配套文件）
			DiskPath = FHotUpdatePackageHelper::GetCookedAssetPath(AssetPath, CookedPlatformDir);
		}
		else if (bIsUAsset)
		{
			// UE 资产但没有 CookedPlatformDir：fallback 到源文件（向后兼容）
			DiskPath = FHotUpdatePackageHelper::GetAssetSourcePath(AssetPath);
		}
		else
		{
			// Non-asset 文件：将虚拟路径转换为绝对路径（使用 HotUpdatePackageHelper::VirtualPathToDiskPath）
			DiskPath = FHotUpdatePackageHelper::VirtualPathToDiskPath(AssetPath);
			if (DiskPath.IsEmpty())
			{
				OutErrorMessage = FString::Printf(TEXT("非资产路径格式无法识别: %s"), *AssetPath);
				return false;
			}
		}

		if (DiskPath.IsEmpty() || !PlatformFile.FileExists(*DiskPath))
		{
			OutErrorMessage = FString::Printf(TEXT("缺少待打包文件: %s (%s)"), *AssetPath, *DiskPath);
			return false;
		}

		// 使用 AssetPath 计算 Pak 内部路径
		FString PakInternalPath = FHotUpdatePackageHelper::GetAssetPakMountPath(AssetPath);

		if (PakInternalPath.IsEmpty())
		{
			OutErrorMessage = FString::Printf(TEXT("无法计算容器内部路径: %s"), *AssetPath);
			return false;
		}

		// UE 资产的虚拟包路径没有扩展名，需要从 DiskPath（源文件）获取扩展名添加到 PakInternalPath
		// 例如：/Game/Maps/Start -> ../../../GameUpdate/Content/Maps/Start.umap
		if (bIsUAsset && !DiskPath.IsEmpty())
		{
			FString DiskExtension = FPaths::GetExtension(DiskPath);
			if (!DiskExtension.IsEmpty() && !PakInternalPath.EndsWith(DiskExtension))
			{
				PakInternalPath += TEXT(".") + DiskExtension;
			}
		}

		// 源路径使用正斜杠
		FString UnixDiskPath = DiskPath;
		FPaths::NormalizeFilename(UnixDiskPath);

		ResponseContent += FString::Printf(TEXT("\"%s\" \"%s\"%s\n"), *UnixDiskPath, *PakInternalPath, *FileFlags);

		int64 FileSize = IFileManager::Get().FileSize(*DiskPath);
		OutTotalSize += FileSize;
		OutValidFileCount++;

		// 只对 UE 资产查找配套文件 (.uexp, .ubulk, .ubulk2)
		// UE5 的 uasset/umap 通常有对应的 .uexp（导出数据）和 .ubulk（批量数据）
		// 基础包中这些文件同时存在，Patch 也必须包含，否则运行时读取越界崩溃
		// Non-asset 文件不需要配套文件
		if (bIsUAsset)
		{
			FString DiskDir = FPaths::GetPath(DiskPath);
			FString BaseFilename = FPaths::GetBaseFilename(DiskPath);
			FString PakInternalDir = FPaths::GetPath(PakInternalPath);
			// 配套文件的基础名需要去掉主文件的扩展名
			// 例如：Lvl_TopDown.umap -> Lvl_TopDown（配套文件是 Lvl_TopDown.uexp）
			FString PakInternalBaseFilename = FPaths::GetBaseFilename(PakInternalPath);
			// 如果 PakInternalBaseFilename 包含扩展名（GetBaseFilename 只去除最后一个），去掉它
			if (PakInternalBaseFilename.Contains(TEXT(".")))
			{
				int32 DotPos = PakInternalBaseFilename.Find(TEXT("."), ESearchCase::IgnoreCase, ESearchDir::FromEnd);
				if (DotPos != INDEX_NONE)
				{
					PakInternalBaseFilename = PakInternalBaseFilename.Left(DotPos);
				}
			}

			static const TArray<FString> CompanionExtensions = { TEXT("uexp"), TEXT("ubulk"), TEXT("m.ubulk"), TEXT("ubulk2"), TEXT("uptnl") };
			for (const FString& CompanionExt : CompanionExtensions)
			{
				// IoStore 自行从主包路径读取 .uexp。
				if (bIoStoreResponse && CompanionExt == TEXT("uexp"))
				{
					continue;
				}
				FString CompanionDiskPath = FPaths::Combine(DiskDir, BaseFilename + TEXT(".") + CompanionExt);
				if (PlatformFile.FileExists(*CompanionDiskPath))
				{
					FString CompanionPakPath = PakInternalDir / (PakInternalBaseFilename + TEXT(".") + CompanionExt);
					FPaths::NormalizeFilename(CompanionPakPath);

					FString UnixCompanionDiskPath = CompanionDiskPath;
					FPaths::NormalizeFilename(UnixCompanionDiskPath);

					ResponseContent += FString::Printf(TEXT("\"%s\" \"%s\"%s\n"), *UnixCompanionDiskPath, *CompanionPakPath, *FileFlags);

					int64 CompanionSize = IFileManager::Get().FileSize(*CompanionDiskPath);
					OutTotalSize += CompanionSize;
					OutValidFileCount++;
				}
			}
		}

		UpdateProgress(TEXT("准备资源"), DiskPath, ++Index, TotalAssets, 0, OutTotalSize);
	}

	if (OutValidFileCount == 0 && bIoStoreResponse)
	{
		UE_LOG(LogHotUpdateEditor, Error, TEXT("没有有效的资源文件可打包"));
		OutErrorMessage = TEXT("没有有效的资源文件可打包");
		return false;
	}

	UE_LOG(LogHotUpdateEditor, Log, TEXT("已准备 %d 个资源文件，总大小: %lld 字节"), OutValidFileCount, OutTotalSize);

	// 添加占位条目确保 PAK mount point 为 ../../../
	// GetCommonRootPath 从所有 Dest 路径计算最长公共前缀作为 mount point
	// 如果所有资源都在同一个子目录下，会导致 mount point 过窄
	// 与基础包 ../../../ 不匹配，运行时无法覆盖基础包内容
	// 使用 Engine/Content 前缀与 GameUpdate/Content 前缀不同，强制公共前缀缩短到 ../../../
	if (!bIoStoreResponse)
	{
		FString ProjectName = FApp::GetProjectName();
		FString PlaceholderSource = FPaths::ProjectDir() / (ProjectName + TEXT(".uproject"));
		if (FPaths::FileExists(*PlaceholderSource))
		{
			FString PlaceholderSourceUnix = PlaceholderSource;
			FPaths::NormalizeFilename(PlaceholderSourceUnix);
			FString PlaceholderDest = FString::Printf(TEXT("../../../Engine/Content/__MountPointPlaceholder__/%s.uproject"), *ProjectName);
			ResponseContent += FString::Printf(TEXT("\"%s\" \"%s\"\n"), *PlaceholderSourceUnix, *PlaceholderDest);
			UE_LOG(LogHotUpdateEditor, Verbose, TEXT("添加 mount point 占位条目: %s -> %s"), *PlaceholderSourceUnix, *PlaceholderDest);
		}
	}

	if (!FFileHelper::SaveStringToFile(ResponseContent, *ResponseFilePath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
	{
		UE_LOG(LogHotUpdateEditor, Error, TEXT("无法创建响应文件: %s"), *ResponseFilePath);
		OutErrorMessage = TEXT("无法创建响应文件");
		return false;
	}

	return true;
}

bool FHotUpdateIoStoreBuilder::PrepareOutputDirectory(
	const FString& OutputPath,
	FString& OutErrorMessage)
{
	IPlatformFile& PlatformFile = IPlatformFile::GetPlatformPhysical();

	FString OutputDir = FPaths::GetPath(OutputPath);
	if (!PlatformFile.CreateDirectoryTree(*OutputDir))
	{
		UE_LOG(LogHotUpdateEditor, Error, TEXT("无法创建输出目录: %s"), *OutputDir);
		OutErrorMessage = TEXT("无法创建输出目录");
		return false;
	}

	return true;
}

FString FHotUpdateIoStoreBuilder::BuildUnrealPakCommandLine(
	const FString& OutputPath,
	const FString& ResponseFilePath,
	const FString& CryptoKeyPath,
	const FHotUpdateIoStoreConfig& Config)
{
	FString ProjectDir = FPaths::ProjectDir();
	FPaths::NormalizeFilename(ProjectDir);

	FString CmdLine = FString::Printf(TEXT("\"%s.pak\" -Create=\"%s\" -projectdir=\"%s\""),
		*OutputPath, *ResponseFilePath, *ProjectDir);
	if (Config.CompressionFormat != TEXT("None"))
	{
		CmdLine += FString::Printf(TEXT(" -compressionformats=%s"), *Config.CompressionFormat);

		if (Config.CompressionLevel > 0)
		{
			CmdLine += FString::Printf(TEXT(" -compressionlevel=%d"), Config.CompressionLevel);
		}
	}

	if (!Config.EncryptionKey.IsEmpty() && !CryptoKeyPath.IsEmpty())
	{
		CmdLine += FString::Printf(TEXT(" -cryptokeys=\"%s\""), *CryptoKeyPath);

		if (Config.bEncryptIndex)
		{
			CmdLine += TEXT(" -encryptindex");
		}
	}

	return CmdLine;
}

bool FHotUpdateIoStoreBuilder::ExecuteUnrealPak(
	const FString& UnrealPakPath,
	const FString& CmdLine,
	FString& OutErrorMessage)
{
	int32 ReturnCode = 0;
	FString StdOut;
	FString StdErr;
	UE_LOG(LogHotUpdateEditor, Log, TEXT("执行 UnrealPak: %s %s"), *UnrealPakPath, *CmdLine);
	const bool bLaunched = FPlatformProcess::ExecProcess(*UnrealPakPath, *CmdLine, &ReturnCode, &StdOut, &StdErr);
	UE_LOG(LogHotUpdateEditor, Log, TEXT("%s"), *StdOut);
	if (!bLaunched || ReturnCode != 0)
	{
		OutErrorMessage = FString::Printf(TEXT("UnrealPak 执行失败 (%d): %s"), ReturnCode, *StdErr);
		return false;
	}
	return true;
}

void FHotUpdateIoStoreBuilder::CleanupTempDirectory(const FString& TempDir)
{
	IPlatformFile::GetPlatformPhysical().DeleteDirectoryRecursively(*TempDir);
}

FString FHotUpdateIoStoreBuilder::GenerateCryptoKeyFile(
	const FString& TempDir,
	const FHotUpdateIoStoreConfig& Config)
{
	if (Config.EncryptionKey.IsEmpty())
	{
		return TEXT("");
	}

	TArray<uint8> Key;
	if ((!UHotUpdateFileUtils::HexToBytes(Config.EncryptionKey, Key) || Key.Num() != 32)
		&& (!FBase64::Decode(Config.EncryptionKey, Key) || Key.Num() != 32))
	{
		UE_LOG(LogHotUpdateEditor, Error, TEXT("容器加密密钥必须是 32 字节的十六进制或 Base64 值"));
		return TEXT("");
	}
	FString CryptoPath = FPaths::Combine(TempDir, TEXT("Crypto.json"));

	const FString CryptoContent = FString::Printf(TEXT(
		"{\n"
		"  \"EncryptionKey\": {\n"
		"    \"Name\": \"%s\",\n"
		"    \"Guid\": \"00000000-0000-0000-0000-000000000000\",\n"
		"    \"Key\": \"%s\"\n"
		"  },\n"
		"  \"bEnablePakSigning\": false\n"
		"}"),
		*Config.ContainerName,
		*FBase64::Encode(Key)
	);

	if (FFileHelper::SaveStringToFile(CryptoContent, *CryptoPath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
	{
		return CryptoPath;
	}

	return TEXT("");
}

void FHotUpdateIoStoreBuilder::UpdateProgress(
	const FString& Stage,
	const FString& CurrentFile,
	int32 ProcessedFiles,
	int32 TotalFiles,
	int64 ProcessedBytes,
	int64 TotalBytes)
{
	{
		FScopeLock Lock(&ProgressCriticalSection);
		CurrentProgress.CurrentStage = Stage;
		CurrentProgress.CurrentFile = CurrentFile;
		CurrentProgress.ProcessedFiles = ProcessedFiles;
		CurrentProgress.TotalFiles = TotalFiles;
		CurrentProgress.ProcessedBytes = ProcessedBytes;
		CurrentProgress.TotalBytes = TotalBytes;
		CurrentProgress.bIsComplete = (ProcessedFiles >= TotalFiles && TotalFiles > 0);
	}

	OnProgress.Broadcast(CurrentProgress);
}
