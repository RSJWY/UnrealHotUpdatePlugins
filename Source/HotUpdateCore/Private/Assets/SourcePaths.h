// Copyright czm. All Rights Reserved.

#pragma once

#include "Snapshot/SourceSnapshot.h"

namespace HotUpdateSnapshot
{
	bool NormalizePackage(FString& Name);
	bool NormalizeDirectory(FString& Name);

	/** 只使用采集时冻结的映射，不查进程当前的挂载表。返回 NAME_None 表示成功。 */
	class FSourcePaths
	{
	public:
		FName Initialize(const TMap<FString, FString>& Mounts, FString& ProblemRoot);
		FName Project(FHotUpdateSourceEntry& Entry) const;

	private:
		TMap<FString, FString> Roots;
	};
}
