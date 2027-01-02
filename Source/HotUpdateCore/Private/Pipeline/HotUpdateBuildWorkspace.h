// Copyright czm. All Rights Reserved.

#pragma once

#include "Build/HotUpdateBuildContext.h"
#include "Templates/UniquePtr.h"

/** 一轮写任务独占。Acquire 允许部分失败；只释放本对象成功取得的资源。 */
class FHotUpdateBuildWorkspace
{
public:
	explicit FHotUpdateBuildWorkspace(FString ProjectRoot);
	~FHotUpdateBuildWorkspace();
	bool Acquire(FHotUpdateBuildContext& Context, TArray<FHotUpdateDiagnostic>& Diagnostics);
	bool Write(EHotUpdateIntermediate File, const FString& Json, TArray<FHotUpdateDiagnostic>& Diagnostics);
	void Release(TArray<FHotUpdateDiagnostic>& Diagnostics);

private:
	bool OwnsWork() const;
	struct FDirectoryHandle;
	struct FLock;
	struct FSharedFile
	{
		FString Path;
		FString Source;
		FString Json;
	};

	FString Project;
	FString Work;
	TUniquePtr<FDirectoryHandle> WorkHandle;
	TArray<TUniquePtr<FLock>> Locks;
	TArray<FSharedFile> Published;
};
