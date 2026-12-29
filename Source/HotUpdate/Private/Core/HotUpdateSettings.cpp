// Copyright czm. All Rights Reserved.

#include "Core/HotUpdateSettings.h"
#include "HotUpdate.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/Paths.h"
#include "Misc/FileHelper.h"
#include "HAL/PlatformFileManager.h"

namespace
{
	const TCHAR* SectionServer = TEXT("Server");
	const TCHAR* SectionDownload = TEXT("Download");
	const TCHAR* SectionStorage = TEXT("Storage");
	const TCHAR* SectionBehavior = TEXT("Behavior");
	const TCHAR* SectionLauncher = TEXT("Launcher");

	constexpr const TCHAR* RuntimeIniRelativePath = TEXT("HotUpdate/HotUpdate.ini");

	FString GetPrimaryIniPath()
	{
		// 故意不放在 Config/ 目录下，避免 UAT 把 Config/**/*.ini 自动打进 pak
		return FPaths::ProjectDir() / RuntimeIniRelativePath;
	}

	FString GetFallbackIniPath()
	{
		return FPaths::ProjectSavedDir() / RuntimeIniRelativePath;
	}

	/// 仅在目标文件不存在时写入新文件；返回 false 表示写入失败（或目录不可创建）
	bool TryWriteNewIni(const FString& IniPath, const FString& Content)
	{
		IPlatformFile& PlatformFile = FPlatformFileManager::Get().GetPlatformFile();
		if (PlatformFile.FileExists(*IniPath))
		{
			return true;
		}

		const FString Directory = FPaths::GetPath(IniPath);
		if (!PlatformFile.DirectoryExists(*Directory) && !PlatformFile.CreateDirectoryTree(*Directory))
		{
			return false;
		}

		return FFileHelper::SaveStringToFile(Content, *IniPath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
	}
}

UHotUpdateSettings::UHotUpdateSettings(bool bLoadConfig)
{
	ResetToDefaults();
	if (bLoadConfig)
	{
		LoadOrCreate();
	}
}

UHotUpdateSettings* UHotUpdateSettings::Get()
{
	static UHotUpdateSettings Instance;
	return &Instance;
}

void UHotUpdateSettings::Reload()
{
	ResetToDefaults();
	LoadOrCreate();
}

bool UHotUpdateSettings::WritePackagedIni(const FString& PackagedProjectDirectory)
{
	IPlatformFile& PlatformFile = FPlatformFileManager::Get().GetPlatformFile();
	const FString Destination = PackagedProjectDirectory / RuntimeIniRelativePath;
	if (PlatformFile.FileExists(*Destination))
	{
		return true;
	}

	const FString Source = GetPrimaryIniPath();
	if (PlatformFile.FileExists(*Source))
	{
		FString ProjectIni;
		return FFileHelper::LoadFileToString(ProjectIni, *Source) && TryWriteNewIni(Destination, ProjectIni);
	}

	const UHotUpdateSettings Defaults(false);
	return TryWriteNewIni(Destination, Defaults.BuildDefaultIniContent());
}

void UHotUpdateSettings::ResetToDefaults()
{
	ManifestUrl = TEXT("");
	ResourceBaseUrl = TEXT("");
	RequestTimeout = 30.0f;
	MaxConcurrentDownloads = 3;
	MaxRetryCount = 3;
	RetryInterval = 2.0f;
	bEnableResume = true;
	DownloadTimeout = 300.0f;
	LocalPakDirectory = TEXT("Saved/HotUpdate");
	bAutoCleanupOldVersions = true;
	UpdateMode = EHotUpdateMode::Online;
	LocalSourceDirectory = TEXT("LocalHotUpdate");
	bAutoCheckOnStartup = true;
	bAutoDownload = true;
	TargetGameMap = TEXT("");
	bAutoEnterTargetMap = true;
	ConfigFilePath.Empty();
}

FString UHotUpdateSettings::GetLocalPakFullPath() const
{
	const FString FullPath = FPaths::IsRelative(LocalPakDirectory)
		? FPaths::ProjectDir() / LocalPakDirectory
		: LocalPakDirectory;
	return FPaths::ConvertRelativePathToFull(FullPath);
}

FString UHotUpdateSettings::GetLocalSourceFullPath() const
{
	const FString FullPath = FPaths::IsRelative(LocalSourceDirectory)
		? FPaths::ProjectDir() / LocalSourceDirectory
		: LocalSourceDirectory;
	return FPaths::ConvertRelativePathToFull(FullPath);
}

bool UHotUpdateSettings::ValidateUrl(const FString& Url, FString& OutErrorMessage)
{
	if (Url.IsEmpty())
	{
		OutErrorMessage = TEXT("URL is empty");
		return false;
	}

	const bool bIsHttps = Url.StartsWith(TEXT("https://"), ESearchCase::IgnoreCase);
	const bool bIsHttp = Url.StartsWith(TEXT("http://"), ESearchCase::IgnoreCase);

	if (!bIsHttps && !bIsHttp)
	{
		OutErrorMessage = TEXT("URL must start with http:// or https://");
		return false;
	}
	return true;
}

void UHotUpdateSettings::LoadOrCreate()
{
	const FString PrimaryPath = GetPrimaryIniPath();
	const FString FallbackPath = GetFallbackIniPath();
	IPlatformFile& PlatformFile = FPlatformFileManager::Get().GetPlatformFile();

	// 1. 已有文件只读取，绝不回写
	if (PlatformFile.FileExists(*PrimaryPath))
	{
		LoadFromFile(PrimaryPath);
		return;
	}
	if (PlatformFile.FileExists(*FallbackPath))
	{
		LoadFromFile(FallbackPath);
		return;
	}

	// 2. 两处都不存在时才创建一次默认文件；本次运行继续使用内存中的默认值
	const FString DefaultContent = BuildDefaultIniContent();
	if (TryWriteNewIni(PrimaryPath, DefaultContent))
	{
		ConfigFilePath = PrimaryPath;
		UE_LOG(LogHotUpdate, Log, TEXT("Created default HotUpdate runtime ini: %s"), *ConfigFilePath);
		return;
	}

	if (TryWriteNewIni(FallbackPath, DefaultContent))
	{
		ConfigFilePath = FallbackPath;
		UE_LOG(LogHotUpdate, Log, TEXT("ProjectDir not writable, created default HotUpdate runtime ini at fallback path: %s"), *ConfigFilePath);
		return;
	}

	UE_LOG(LogHotUpdate, Warning, TEXT("Failed to create HotUpdate.ini in ProjectDir or ProjectSavedDir. Using built-in defaults."));
}

void UHotUpdateSettings::LoadFromFile(const FString& IniPath)
{
	// 使用独立的 FConfigFile 纯读解析，不经过 GConfig 缓存，也不会触发 Flush / SaveConfig
	FConfigFile ConfigFile;
	ConfigFile.Read(IniPath);

	FString Value;
	float FloatValue = 0.0f;
	int32 IntValue = 0;
	bool BoolValue = false;

	if (ConfigFile.GetString(SectionServer, TEXT("ManifestUrl"), Value))
	{
		FString Error;
		if (ValidateUrl(Value, Error))
		{
			ManifestUrl = Value;
		}
		else
		{
			UE_LOG(LogHotUpdate, Warning, TEXT("Invalid ManifestUrl in %s: [%s] (%s), keeping default [%s]"), *IniPath, *Value, *Error, *ManifestUrl);
		}
	}

	if (ConfigFile.GetString(SectionServer, TEXT("ResourceBaseUrl"), Value))
	{
		FString Error;
		if (ValidateUrl(Value, Error))
		{
			ResourceBaseUrl = Value;
		}
		else
		{
			UE_LOG(LogHotUpdate, Warning, TEXT("Invalid ResourceBaseUrl in %s: [%s] (%s), keeping default [%s]"), *IniPath, *Value, *Error, *ResourceBaseUrl);
		}
	}

	if (ConfigFile.GetFloat(SectionServer, TEXT("RequestTimeout"), FloatValue))
	{
		RequestTimeout = FMath::Max(1.0f, FloatValue);
	}

	if (ConfigFile.GetInt(SectionDownload, TEXT("MaxConcurrentDownloads"), IntValue))
	{
		MaxConcurrentDownloads = FMath::Clamp(IntValue, 1, 10);
	}
	if (ConfigFile.GetInt(SectionDownload, TEXT("MaxRetryCount"), IntValue))
	{
		MaxRetryCount = FMath::Clamp(IntValue, 0, 10);
	}
	if (ConfigFile.GetFloat(SectionDownload, TEXT("RetryInterval"), FloatValue))
	{
		RetryInterval = FMath::Clamp(FloatValue, 1.0f, 60.0f);
	}
	if (ConfigFile.GetBool(SectionDownload, TEXT("bEnableResume"), BoolValue))
	{
		bEnableResume = BoolValue;
	}
	if (ConfigFile.GetFloat(SectionDownload, TEXT("DownloadTimeout"), FloatValue))
	{
		DownloadTimeout = FMath::Max(10.0f, FloatValue);
	}

	if (ConfigFile.GetString(SectionStorage, TEXT("LocalPakDirectory"), Value) && !Value.IsEmpty())
	{
		LocalPakDirectory = Value;
	}
	if (ConfigFile.GetBool(SectionStorage, TEXT("bAutoCleanupOldVersions"), BoolValue))
	{
		bAutoCleanupOldVersions = BoolValue;
	}
	if (ConfigFile.GetString(SectionStorage, TEXT("LocalSourceDirectory"), Value) && !Value.IsEmpty())
	{
		LocalSourceDirectory = Value;
	}

	if (ConfigFile.GetString(SectionBehavior, TEXT("UpdateMode"), Value) && !Value.IsEmpty())
	{
		if (Value.Equals(TEXT("Local"), ESearchCase::IgnoreCase) || Value == TEXT("1"))
		{
			UpdateMode = EHotUpdateMode::Local;
		}
		else if (Value.Equals(TEXT("Online"), ESearchCase::IgnoreCase) || Value == TEXT("0"))
		{
			UpdateMode = EHotUpdateMode::Online;
		}
		else
		{
			UE_LOG(LogHotUpdate, Warning, TEXT("Unknown UpdateMode [%s] in %s, keeping default"), *Value, *IniPath);
		}
	}
	if (ConfigFile.GetBool(SectionBehavior, TEXT("bAutoCheckOnStartup"), BoolValue))
	{
		bAutoCheckOnStartup = BoolValue;
	}
	if (ConfigFile.GetBool(SectionBehavior, TEXT("bAutoDownload"), BoolValue))
	{
		bAutoDownload = BoolValue;
	}

	if (ConfigFile.GetString(SectionLauncher, TEXT("TargetGameMap"), Value))
	{
		TargetGameMap = Value;
	}
	if (ConfigFile.GetBool(SectionLauncher, TEXT("bAutoEnterTargetMap"), BoolValue))
	{
		bAutoEnterTargetMap = BoolValue;
	}

	ConfigFilePath = IniPath;
	UE_LOG(LogHotUpdate, Log, TEXT("Loaded HotUpdate runtime ini: %s"), *IniPath);
}

FString UHotUpdateSettings::BuildDefaultIniContent() const
{
	return FString::Printf(
		TEXT("; 热更运行时配置。修改后重启游戏，编辑器中重新开始 PIE 即可生效。\n")
		TEXT("; 游戏只在配置文件缺失时生成默认配置，已有文件由你手动维护。\n")
		TEXT("\n[Server]\n")
		TEXT("; 联机模式的版本入口，填写 latest.json 的完整 HTTP 或 HTTPS 地址。\n")
		TEXT("ManifestUrl=\"%s\"\n")
		TEXT("; 请求版本入口和清单的超时时间，单位为秒，最小 1。\n")
		TEXT("RequestTimeout=%.1f\n")
		TEXT("\n[Download]\n")
		TEXT("; 以下选项用于联机下载。最大并发数可填 1 到 10。\n")
		TEXT("MaxConcurrentDownloads=%d\n")
		TEXT("; 单个下载任务失败后的最大重试次数，可填 0 到 10。\n")
		TEXT("MaxRetryCount=%d\n")
		TEXT("; 两次下载尝试之间的等待时间，单位为秒，可填 1 到 60。\n")
		TEXT("RetryInterval=%.1f\n")
		TEXT("; True 启用断点续传，False 关闭。\n")
		TEXT("bEnableResume=%s\n")
		TEXT("; 补丁文件下载超时时间，单位为秒，最小 10。\n")
		TEXT("DownloadTimeout=%.1f\n")
		TEXT("\n[Storage]\n")
		TEXT("; 两种模式共用的补丁安装和缓存目录。相对路径以项目目录为起点。\n")
		TEXT("LocalPakDirectory=\"%s\"\n")
		TEXT("; True 在安装成功后清理当前清单已不再引用的旧补丁版本目录。\n")
		TEXT("bAutoCleanupOldVersions=%s\n")
		TEXT("; 本地模式的补丁源。支持绝对路径和相对项目目录的路径。\n")
		TEXT("; 可填含 latest.json 或 manifest.json 的目录，也可直接指向其中一个文件。\n")
		TEXT("; 拷贝补丁时保留版本、平台和 Paks 的相对目录结构，并使用独立于安装缓存的目录。\n")
		TEXT("LocalSourceDirectory=\"%s\"\n")
		TEXT("\n[Behavior]\n")
		TEXT("; Online 从服务器下载，填写 [Server] 的 ManifestUrl。\n")
		TEXT("; Local 从磁盘复制补丁，填写 [Storage] 的 LocalSourceDirectory。\n")
		TEXT("UpdateMode=%s\n")
		TEXT("; True 在启动时自动检查更新。设为 False 时，在启动界面点击“检查更新”。\n")
		TEXT("bAutoCheckOnStartup=%s\n")
		TEXT("; True 查到更新后自动下载或复制。设为 False 时，在启动界面手动确认。\n")
		TEXT("bAutoDownload=%s\n")
		TEXT("\n[Launcher]\n")
		TEXT("; 热更启动界面要进入的主地图，填写长包名，例如 /Game/TopDown/Lvl_TopDown。\n")
		TEXT("TargetGameMap=\"%s\"\n")
		TEXT("; True 在无更新或安装成功后自动进入主地图，False 时手动点击“进入游戏”。\n")
		TEXT("bAutoEnterTargetMap=%s\n"),
		*ManifestUrl,
		RequestTimeout,
		MaxConcurrentDownloads,
		MaxRetryCount,
		RetryInterval,
		bEnableResume ? TEXT("True") : TEXT("False"),
		DownloadTimeout,
		*LocalPakDirectory,
		bAutoCleanupOldVersions ? TEXT("True") : TEXT("False"),
		*LocalSourceDirectory,
		UpdateMode == EHotUpdateMode::Local ? TEXT("Local") : TEXT("Online"),
		bAutoCheckOnStartup ? TEXT("True") : TEXT("False"),
		bAutoDownload ? TEXT("True") : TEXT("False"),
		*TargetGameMap,
		bAutoEnterTargetMap ? TEXT("True") : TEXT("False"));
}
