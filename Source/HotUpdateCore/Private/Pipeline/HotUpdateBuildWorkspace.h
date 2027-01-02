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
	/** 首包基线和恢复记录可能需要另一把输出锁。沿用本轮系统锁和统一释放路径。 */
	bool LockOutput(const FString& Path, TArray<FHotUpdateDiagnostic>& Diagnostics);
	const FString& GetProjectRoot() const { return Project; }
	bool HasWriteAccess(const FHotUpdateBuildContext& Context) const;
	bool Write(EHotUpdateIntermediate File, const FString& Json, TArray<FHotUpdateDiagnostic>& Diagnostics);
	void Release(TArray<FHotUpdateDiagnostic>& Diagnostics);

private:
	bool Take(const FString& Path, FName Step, TArray<FHotUpdateDiagnostic>& Diagnostics);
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
	TArray<FString> HeldKeys;
	TArray<TUniquePtr<FLock>> Locks;
	TArray<FSharedFile> Published;
};
