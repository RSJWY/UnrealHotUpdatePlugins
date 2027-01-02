// Copyright czm. All Rights Reserved.

#pragma once

#include "Snapshot/SourceSnapshot.h"
#include "GenericPlatform/GenericPlatformFile.h"

namespace HotUpdateSnapshot
{
	/** 仅替换文件系统边界；测试与实盘共用映射、重试、限流及失败判定。 */
	class FSourceFileReader
	{
	public:
		virtual ~FSourceFileReader() = default;
		virtual FFileStatData Stat(const FString& Path);
		virtual FString Hash(const FString& Path, const FHotUpdateSnapshotControl& Control);

		bool ReadFiles(FHotUpdateSourceSnapshot& Out, const FHotUpdateSnapshotControl& Control);
	};

	bool Fail(FHotUpdateSourceSnapshot& Out, FName Code, const FString& Key, const TCHAR* Message);
	bool Cancelled(FHotUpdateSourceSnapshot& Out, const FHotUpdateSnapshotControl& Control);
	FHotUpdateSourceSnapshot Build(const FHotUpdateBuildRequest& Request, const FHotUpdateProjectInputs& Inputs,
		FSourceFileReader& Files, const FHotUpdateSnapshotControl& Control = {});
}
