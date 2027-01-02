// Copyright czm. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"

/** 只为仍走旧打包实现的三个 Builder 保活。后台绝不等待游戏线程。 */
class FHotUpdateLegacyBuilds
{
public:
	static void Startup();
	static void Shutdown();
	static bool CanStart();

	template<typename BuilderType, typename WorkType, typename FinishType>
	static void Start(TSharedRef<BuilderType> Owner, WorkType Work, FinishType Finish)
	{
		using TResult = decltype(Work());
		auto Result = MakeShared<TResult>();
		Launch([Result, Work = MoveTemp(Work)] { *Result = Work(); },
			[Owner] { Owner->CancelBuild(); },
			[Owner] { Owner->FlushProgress(); },
			[Owner, Result, Finish = MoveTemp(Finish)](bool bShutdown)
			{
				// Join 后才允许复用 Builder；关闭时释放任务，不再向面板发事件。
				if (bShutdown) Owner->bIsBuilding = false;
				else Finish(MoveTemp(*Result));
			});
	}

private:
	static void Launch(TUniqueFunction<void()> Work, TUniqueFunction<void()> Cancel,
		TUniqueFunction<void()> Flush, TUniqueFunction<void(bool)> Finish);
};
