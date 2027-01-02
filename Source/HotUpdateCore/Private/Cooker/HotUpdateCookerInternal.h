// Copyright czm. All Rights Reserved.

#pragma once

#include "Cooker/HotUpdateCooker.h"

class FJsonObject;

namespace HotUpdateCook
{
	using ECook = EHotUpdatePatchCookMode;
	using EFormat = EHotUpdateBuildContainerMode;
	using EPlatform = EHotUpdateBuildPlatform;
	using ETexture = EHotUpdateBuildTextureFormat;

	bool ValidEnvironment(const FHotUpdateCookEnvironment& Env);
	bool ValidTarget(EPlatform Platform, ETexture Texture, EFormat Format);
	FHotUpdateNativeToolResult RunCook(const FHotUpdateCookEnvironment& Env, const FHotUpdateCookRequest& Request,
		const FString& OutputDirectory, const FHotUpdateCooker::FRunTool& Run);

	bool Error(FHotUpdateCookResult& Out, FName Code, const FString& Key, const FString& Message);
	bool GetWriteTime(const FString& Path, int64& Time);
	FString HashSnapshot(const FHotUpdateSourceSnapshot& Snapshot);
	// 只从请求和本机文件构造期望值。旧记录中的路径不得参与查找或拼接。
	TSharedPtr<FJsonObject> ReadInputs(const FHotUpdateCookEnvironment& Env, const FHotUpdateCookRequest& Request,
		const FHotUpdateSnapshotControl& Control, FHotUpdateCookResult& Out);
	bool VerifyCache(const FString& Path, const TSharedRef<FJsonObject>& Inputs, bool bWrite,
		const TArray<FHotUpdateCookFile>& Candidates, const TSet<FString>& Required, FHotUpdateCookResult& Out);
}
