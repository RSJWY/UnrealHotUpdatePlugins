// Copyright czm. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "HotUpdateEditorTypes.h"
#include "HAL/CriticalSection.h"

/**
 * 版本管理器
 * 管理基础包和更新包的版本链
 */
class HOTUPDATEEDITOR_API FHotUpdateVersionManager
{
public:
	FHotUpdateVersionManager() = default;
	/** 管理指定工程的注册表；默认使用当前工程 Saved。静态路径工具仍对应当前工程。 */
	explicit FHotUpdateVersionManager(const FString& InSavedDir) : RegistrySavedDir(InSavedDir) {}

	/** 旧 Builder 仍直接写目标目录，必须在首次写入前拒绝可见冲突。只读，不触发注册表迁移。 */
	static bool CheckNewTarget(const FString& Version, EHotUpdatePlatform Platform,
		const TArray<FString>& Directories, FString& OutError);

	/**
	 * 注册版本
	 */
	bool RegisterVersion(const FHotUpdateEditorVersionInfo& VersionInfo);

	/**
	 * 注销版本
	 */
	bool UnregisterVersion(const FString& VersionString, EHotUpdatePlatform Platform);

	/**
	 * 批量注销同一平台下的多个版本，只保存一次注册表；至少一个版本条目存在时返回保存结果
	 */
	bool UnregisterVersions(const TArray<FString>& VersionStrings, EHotUpdatePlatform Platform);

	/**
	 * 获取版本历史
	 */
	TArray<FHotUpdateEditorVersionInfo> GetVersionHistory(EHotUpdatePlatform Platform);

	/**
	 * 获取版本信息
	 */
	FHotUpdateEditorVersionInfo GetVersionInfo(const FString& VersionString, EHotUpdatePlatform Platform);

	/**
	 * 获取基础版本列表
	 */
	TArray<FString> GetBaseVersions(EHotUpdatePlatform Platform);

	/**
	 * 获取所有可选择版本（用于版本选择器）
	 * 包括基础版本和热更版本
	 */
	TArray<FHotUpdateVersionSelectItem> GetSelectableVersions(EHotUpdatePlatform Platform);

	/**
	 * 获取版本存储根目录
	 */
	static FString GetVersionRootDir();

	/**
	 * 获取版本目录
	 */
	static FString GetVersionDir(const FString& VersionString, EHotUpdatePlatform Platform);

	/**
	 * 获取版本目录（考虑 Android 纹理格式后缀，如 Android_ASTC）
	 */
	static FString GetVersionDir(const FString& VersionString, EHotUpdatePlatform Platform, EHotUpdateAndroidTextureFormat AndroidTextureFormat);

	/**
	 * 检查版本是否存在
	 */
	bool VersionExists(const FString& VersionString, EHotUpdatePlatform Platform);

	/**
	 * 强制重新加载版本注册表
	 */
	void ReloadRegistry();

private:
	/**
	 * 加载版本注册表
	 */
	bool LoadVersionRegistry();

	/** 只有确认过的磁盘视图可以替换内存表。无增删时只处理管理页的历史路径迁移。 */
	bool UpdateRegistry(const FHotUpdateEditorVersionInfo* Add,
		const TArray<FString>& RemoveVersions, EHotUpdatePlatform Platform);

	/**
	 * 解析版本号
	 */
	static bool ParseVersionString(const FString& VersionString, int32& OutMajor, int32& OutMinor, int32& OutPatch, int32& OutBuild);

	/**
	 * 比较版本号
	 * @return -1: A < B, 0: A == B, 1: A > B
	 */
	static int32 CompareVersions(const FString& A, const FString& B);

private:
	FString RegistrySavedDir;

	/// 版本注册表（版本号 -> 平台 -> 版本信息）
	TMap<FString, TMap<EHotUpdatePlatform, FHotUpdateEditorVersionInfo>> VersionRegistry;

	/// 注册表是否已加载
	bool bRegistryLoaded = false;

	/// 注册表访问锁
	mutable FCriticalSection RegistryLock;
};
