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
	HU_LOG(this, Warning, TEXT("UHotUpdateDownloaderBase::Initialize called on base class. Override in platform-specific subclass."));
	OnComplete.Broadcast(false, TEXT("Initialize not implemented"));
}

void UHotUpdateDownloaderBase::AddDownloadTask(const FString& Url, const FString& SavePath, int64 ExpectedSize, const FString& InExpectedHash)
{
	HU_LOG(this, Warning, TEXT("UHotUpdateDownloaderBase::AddDownloadTask called on base class. Override in platform-specific subclass."));
}

void UHotUpdateDownloaderBase::AddManifestDownloadTasks(const TArray<FHotUpdateContainerInfo>& Containers,
	const FString& ReleaseRootUrl, const FString& FilesRoot)
{
	const FString PlatformName = FPlatformProperties::PlatformName();
	for (const FHotUpdateContainerInfo& Container : Containers)
	{
		const FString ContainerDirectory = HotUpdateUrl::GetContainerDirectory(ReleaseRootUrl, Container.OriginVersion, PlatformName);
		AddContainerFiles(Container, ContainerDirectory, FilesRoot);
	}
	HU_LOG(this, Log, TEXT("Added %d container download tasks from explicit origin versions"), Containers.Num());
}

void UHotUpdateDownloaderBase::AddContainerFiles(const FHotUpdateContainerInfo& Container,
	const FString& ContainerDirectory, const FString& SaveDir)
{
	const FString ContainerSaveDir = Container.OriginVersion.IsEmpty() ? FString() : SaveDir / Container.OriginVersion;
	auto DownloadFile = [&](const FHotUpdateFileInfo& File)
	{
		if (!File.Path.IsEmpty() && File.Size > 0 && !ContainerSaveDir.IsEmpty() && !ContainerDirectory.IsEmpty())
		{
			AddDownloadTask(ContainerDirectory / File.Path, ContainerSaveDir / File.Path, File.Size, File.Hash);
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
	HU_LOG(this, Warning, TEXT("UHotUpdateDownloaderBase::StartDownload called on base class. Override in platform-specific subclass."));
	OnComplete.Broadcast(false, TEXT("StartDownload not implemented"));
}

void UHotUpdateDownloaderBase::PauseDownload()
{
	HU_LOG(this, Warning, TEXT("UHotUpdateDownloaderBase::PauseDownload called on base class. Override in platform-specific subclass."));
}

void UHotUpdateDownloaderBase::ResumeDownload()
{
	HU_LOG(this, Warning, TEXT("UHotUpdateDownloaderBase::ResumeDownload called on base class. Override in platform-specific subclass."));
}

void UHotUpdateDownloaderBase::CancelDownload(bool bDeleteTempFiles)
{
	HU_LOG(this, Warning, TEXT("UHotUpdateDownloaderBase::CancelDownload called on base class. Override in platform-specific subclass."));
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
	HU_LOG(nullptr, Log, TEXT("Creating Android downloader"));
	return NewObject<UHotUpdateHttpDownloader>(Outer);
#elif PLATFORM_IOS
	HU_LOG(nullptr, Log, TEXT("Creating iOS downloader"));
	return NewObject<UHotUpdateHttpDownloader>(Outer);
#else
	HU_LOG(nullptr, Log, TEXT("Creating HTTP downloader"));
	return NewObject<UHotUpdateHttpDownloader>(Outer);
#endif
}
