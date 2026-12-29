// Copyright czm. All Rights Reserved.

#include "Download/HotUpdateDownloaderBase.h"
#include "Download/HotUpdateHttpDownloader.h"
#include "HotUpdate.h"
#include "Core/HotUpdateUrl.h"

#if PLATFORM_ANDROID
#include "Download/HotUpdateAndroidDownloader.h"
#elif PLATFORM_IOS
#include "Download/HotUpdateIOSDownloader.h"
#endif

UHotUpdateDownloaderBase::UHotUpdateDownloaderBase()
{
}

void UHotUpdateDownloaderBase::Initialize(int32 InMaxConcurrentDownloads)
{
	UE_LOG(LogHotUpdate, Warning, TEXT("UHotUpdateDownloaderBase::Initialize called on base class. Override in platform-specific subclass."));
	OnComplete.Broadcast(false, TEXT("Initialize not implemented"));
}

void UHotUpdateDownloaderBase::AddDownloadTask(const FString& Url, const FString& SavePath, int64 ExpectedSize, const FString& InExpectedHash)
{
	UE_LOG(LogHotUpdate, Warning, TEXT("UHotUpdateDownloaderBase::AddDownloadTask called on base class. Override in platform-specific subclass."));
}

void UHotUpdateDownloaderBase::AddContainerDownloadTasks(const TArray<FHotUpdateContainerInfo>& Containers, const FString& BaseUrl, const FString& SaveDir)
{
	// 显式配置 ResourceBaseUrl 的旧发布目录按 <版本>/<平台> 查找容器。
	const FString PlatformName = FPlatformProperties::PlatformName();
	for (const FHotUpdateContainerInfo& Container : Containers)
	{
		const FString ContainerDirectory = Container.Version.IsEmpty() || BaseUrl.IsEmpty()
			? BaseUrl : BaseUrl / Container.Version / PlatformName;
		AddContainerFiles(Container, ContainerDirectory, SaveDir);
	}
	UE_LOG(LogHotUpdate, Log, TEXT("Added %d container download tasks"), Containers.Num());
}

void UHotUpdateDownloaderBase::AddManifestDownloadTasks(const TArray<FHotUpdateContainerInfo>& Containers,
	const FString& ManifestDirectory, const FString& ManifestVersion, const FString& SaveDir)
{
	const FString PlatformName = FPlatformProperties::PlatformName();
	for (const FHotUpdateContainerInfo& Container : Containers)
	{
		const FString ContainerDirectory = HotUpdateUrl::GetContainerDirectory(ManifestDirectory, ManifestVersion,
			Container.Version, PlatformName);
		AddContainerFiles(Container, ContainerDirectory, SaveDir);
	}
	UE_LOG(LogHotUpdate, Log, TEXT("Added %d container download tasks from manifest"), Containers.Num());
}

void UHotUpdateDownloaderBase::AddContainerFiles(const FHotUpdateContainerInfo& Container,
	const FString& ContainerDirectory, const FString& SaveDir)
{
	const FString ContainerSaveDir = Container.Version.IsEmpty() ? SaveDir : FPaths::GetPath(SaveDir) / Container.Version;
	auto DownloadFile = [&](const FHotUpdateFileInfo& File)
	{
		if (!File.Path.IsEmpty() && File.Size > 0)
		{
			const FString Url = ContainerDirectory.IsEmpty() ? Container.CustomDownloadUrl : ContainerDirectory / File.Path;
			AddDownloadTask(Url, ContainerSaveDir / File.Path, File.Size, File.Hash);
		}
	};
	DownloadFile(Container.UtocFile);
	DownloadFile(Container.UcasFile);
	DownloadFile(Container.PakFile);
	for (const FHotUpdateFileInfo& File : Container.AdditionalFiles)
	{
		DownloadFile(File);
	}
}

void UHotUpdateDownloaderBase::StartDownload()
{
	UE_LOG(LogHotUpdate, Warning, TEXT("UHotUpdateDownloaderBase::StartDownload called on base class. Override in platform-specific subclass."));
	OnComplete.Broadcast(false, TEXT("StartDownload not implemented"));
}

void UHotUpdateDownloaderBase::PauseDownload()
{
	UE_LOG(LogHotUpdate, Warning, TEXT("UHotUpdateDownloaderBase::PauseDownload called on base class. Override in platform-specific subclass."));
}

void UHotUpdateDownloaderBase::ResumeDownload()
{
	UE_LOG(LogHotUpdate, Warning, TEXT("UHotUpdateDownloaderBase::ResumeDownload called on base class. Override in platform-specific subclass."));
}

void UHotUpdateDownloaderBase::CancelDownload(bool bDeleteTempFiles)
{
	UE_LOG(LogHotUpdate, Warning, TEXT("UHotUpdateDownloaderBase::CancelDownload called on base class. Override in platform-specific subclass."));
}

FHotUpdateProgress UHotUpdateDownloaderBase::GetProgress() const
{
	return FHotUpdateProgress();
}

bool UHotUpdateDownloaderBase::IsDownloading() const
{
	return false;
}

bool UHotUpdateDownloaderBase::IsPaused() const
{
	return false;
}

void UHotUpdateDownloaderBase::UpdateProgressCalculation(int64 TotalDownloaded, FHotUpdateProgress& InOutProgress,
	double& InOutLastProgressUpdateTime, int64& InOutLastDownloadedBytes, float UpdateInterval)
{
	double CurrentTime = FPlatformTime::Seconds();
	double ElapsedTime = CurrentTime - InOutLastProgressUpdateTime;

	if (ElapsedTime >= UpdateInterval)
	{
		int64 BytesSinceLastUpdate = TotalDownloaded - InOutLastDownloadedBytes;
		InOutProgress.DownloadSpeed = (float)(BytesSinceLastUpdate / ElapsedTime);

		if (InOutProgress.DownloadSpeed > 0)
		{
			int64 RemainingBytes = InOutProgress.TotalBytes - TotalDownloaded;
			InOutProgress.RemainingTime = (float)(RemainingBytes / InOutProgress.DownloadSpeed);
		}
		else
		{
			// 速度为 0 时，剩余时间设为 -1 表示"计算中"
			InOutProgress.RemainingTime = -1.0f;
		}

		InOutLastProgressUpdateTime = CurrentTime;
		InOutLastDownloadedBytes = TotalDownloaded;
	}
}

// == 工厂函数 ==
UHotUpdateDownloaderBase* UHotUpdateDownloaderBase::CreateDownloader(UObject* Outer)
{
#if PLATFORM_ANDROID
	UE_LOG(LogHotUpdate, Log, TEXT("Creating Android downloader"));
	return NewObject<UHotUpdateHttpDownloader>(Outer);
#elif PLATFORM_IOS
	UE_LOG(LogHotUpdate, Log, TEXT("Creating iOS downloader"));
	return NewObject<UHotUpdateHttpDownloader>(Outer);
#else
	UE_LOG(LogHotUpdate, Log, TEXT("Creating HTTP downloader"));
	return NewObject<UHotUpdateHttpDownloader>(Outer);
#endif
}
