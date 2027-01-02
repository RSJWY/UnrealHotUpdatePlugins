// Copyright czm. All Rights Reserved.

#pragma once

#if WITH_DEV_AUTOMATION_TESTS

#include "Build/HotUpdateBuildPipeline.h"
#include "CoreGlobals.h"
#include "HAL/PlatformProcess.h"
#include "Tests/PatchTestFiles.h"

namespace HotUpdatePipelineEvidence
{
	struct FRoot : HotUpdateBaselineTests::FTestDirectory
	{
		FRoot() : FTestDirectory(FPlatformProcess::UserTempDir()) {}
		~FRoot()
		{
			if (!bOwned) return;
			// 只移除夹具下的已知空目录，失败现场及未知文件不作递归处理。
			for (const FString& Project : { Root, Root / TEXT("A"), Root / TEXT("B") })
			{
				for (const TCHAR* Dir : { TEXT("Intermediate"), TEXT("Saved/HotUpdateBuild/Temp"),
					TEXT("Saved/HotUpdateBuild"), TEXT("Saved") })
				{
					IFileManager::Get().DeleteDirectory(*(Project / Dir));
				}
				if (Project != Root) IFileManager::Get().DeleteDirectory(*Project);
			}
		}
	};

	// 串行步骤写入，异步用例只在服务回收任务后读。线程串与步骤 ID 按位置一一对应。
	struct FStepTrace
	{
		TArray<FName> Calls;
		FString Threads;
		FString Work;
		bool bOwnedWork = false;

		void Enter(const FHotUpdateBuildStep& Step, const FHotUpdateBuildContext& Context)
		{
			if (Calls.IsEmpty())
			{
				Work = Context.ResolvedPaths.WorkingDirectory;
				bOwnedWork = !Work.IsEmpty() && Work.EndsWith(Context.RunId.ToString(EGuidFormats::Digits))
					&& FPaths::DirectoryExists(Work);
			}
			Calls.Add(Step.StepId);
			Threads += IsInGameThread() ? TEXT("G") : TEXT("W");
		}

		bool Released() const { return bOwnedWork && !FPaths::DirectoryExists(Work); }

		FString Summary(const FHotUpdateBuildOutcome& Result, int32 Completions) const
		{
			FString Diagnostics;
			for (const auto& Item : Result.Diagnostics)
			{
				if (!Diagnostics.IsEmpty()) Diagnostics += TEXT(",");
				Diagnostics += Item.Code.ToString() + TEXT("@") + Item.Step.ToString();
			}
			const FString Ids = FString::JoinBy(Calls, TEXT(","), [](FName Id) { return Id.ToString(); });
			return FString::Printf(TEXT("mock=1 Run=%s kind=%d status=%d diag=%s steps=%d ids=%s threads=%s completions=%d released=%s"),
				*Result.RunId.ToString(), int32(Result.Kind), int32(Result.Status), Diagnostics.IsEmpty() ? TEXT("-") : *Diagnostics,
				Calls.Num(), Calls.IsEmpty() ? TEXT("-") : *Ids, Calls.IsEmpty() ? TEXT("-") : *Threads, Completions,
				Work.IsEmpty() ? TEXT("na") : Released() ? TEXT("1") : TEXT("0"));
		}
	};
}

#endif
