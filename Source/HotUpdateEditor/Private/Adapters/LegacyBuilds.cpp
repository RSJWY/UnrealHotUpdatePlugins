// Copyright czm. All Rights Reserved.

#include "Adapters/LegacyBuilds.h"

#include "Containers/Ticker.h"
#include "HAL/Thread.h"
#include <atomic>

namespace HotUpdateLegacy
{
	struct FJob
	{
		FThread Worker;
		std::atomic<bool> Done{false};
		TUniqueFunction<void()> Cancel;
		TUniqueFunction<void()> Flush;
		TUniqueFunction<void(bool)> Finish;
	};

	static TArray<TUniquePtr<FJob>> Jobs;
	static FTSTicker::FDelegateHandle Handle;
	static bool bStopping = true;

	static bool Tick(float)
	{
		check(IsInGameThread());
		for (int32 Index = Jobs.Num() - 1; Index >= 0; --Index)
		{
			FJob* Job = Jobs[Index].Get();
			if (!Job->Done)
			{
				Job->Flush();
				continue;
			}
			auto Completed = MoveTemp(Jobs[Index]);
			Jobs.RemoveAt(Index);
			Completed->Worker.Join();
			Completed->Flush();
			Completed->Finish(false);
		}
		return true;
	}
}

void FHotUpdateLegacyBuilds::Startup()
{
	HotUpdateLegacy::bStopping = false;
}

bool FHotUpdateLegacyBuilds::CanStart()
{
	check(IsInGameThread());
	return !HotUpdateLegacy::bStopping && FPlatformProcess::SupportsMultithreading();
}

void FHotUpdateLegacyBuilds::Launch(TUniqueFunction<void()> Work, TUniqueFunction<void()> Cancel,
	TUniqueFunction<void()> Flush, TUniqueFunction<void(bool)> Finish)
{
	using namespace HotUpdateLegacy;
	check(CanStart());
	if (!Handle.IsValid())
	{
		Handle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateStatic(&Tick));
	}
	FJob* Job = Jobs.Add_GetRef(MakeUnique<FJob>()).Get();
	Job->Cancel = MoveTemp(Cancel);
	Job->Flush = MoveTemp(Flush);
	Job->Finish = MoveTemp(Finish);
	Job->Worker = FThread(TEXT("HotUpdateLegacyBuild"), [Job, Work = MoveTemp(Work)]
	{
		Work();
		Job->Done = true;
	});
}

void FHotUpdateLegacyBuilds::Shutdown()
{
	using namespace HotUpdateLegacy;
	check(IsInGameThread());
	bStopping = true;
	FTSTicker::RemoveTicker(Handle);
	Handle.Reset();
	for (auto& Job : Jobs) Job->Cancel();
	for (auto& Job : Jobs)
	{
		Job->Worker.Join();
		Job->Finish(true);
	}
	Jobs.Reset();
}
