// Copyright czm. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Core/HotUpdateTypes.h"

/**
 * 热更新运行时设置
 *
 * 唯一来源是运行时散文件 HotUpdate.ini，不走 UDeveloperSettings / DefaultGame.ini：
 * - 首次访问时若文件不存在，按内置默认值自动创建一次；
 * - 文件已存在时只读取，之后任何启动都不会覆写或回写该文件；
 * - 优先路径：FPaths::ProjectDir()/HotUpdate/HotUpdate.ini
 *   （编辑器下为 <工程根>/HotUpdate/HotUpdate.ini，Windows 打包后为 <包根>/<GameName>/HotUpdate/HotUpdate.ini），
 *   该目录不在 Config/ 下，不会被打包流程当作引擎 ini 收进 pak；
 * - 写权限不足（如安装到 Program Files）时回退到 FPaths::ProjectSavedDir()/HotUpdate/HotUpdate.ini。
 *   修改 ini 后重启游戏生效；手动删除 ini 可在下次启动时按默认值重新生成。
 */
class HOTUPDATE_API UHotUpdateSettings
{
public:
	/// 获取全局设置实例（首次调用时同步完成加载或自动创建）
	static UHotUpdateSettings* Get();

	/// 重新从磁盘加载 ini：先重置为内置默认值再读取，避免配置键被删后残留旧值
	/// （用于 GameInstance 子系统初始化，保证 PIE 重启后修改 ini 能立即生效）
	void Reload();

	/// 获取本地 Pak 存储完整路径
	FString GetLocalPakFullPath() const;

	/// 获取本地模式资源源目录完整路径（支持绝对路径或相对 ProjectDir 的路径）
	FString GetLocalSourceFullPath() const;

	/// 本次实际读取或创建的配置文件完整路径
	const FString& GetConfigFilePath() const { return ConfigFilePath; }

	/// 验证 URL 是否有效（协议格式、非空）
	static bool ValidateUrl(const FString& Url, FString& OutErrorMessage);

	/// 将项目配置或内置默认值写入打包产物的散文件配置。
	static bool WritePackagedIni(const FString& PackagedProjectDirectory);

	// == 服务器配置 ==

	/// 版本检查 URL（latest.json，返回最新版本号和 manifest 地址）
	FString ManifestUrl;

	/// 旧发布布局的资源下载根地址。为空时从清单所在目录下载。
	FString ResourceBaseUrl;

	/// 请求超时时间（秒，最小 1）
	float RequestTimeout;

	// == 下载配置 ==

	/// 最大并发下载数（1~10）
	int32 MaxConcurrentDownloads;

	/// 下载重试次数（0~10）
	int32 MaxRetryCount;

	/// 重试间隔（秒，1~60）
	float RetryInterval;

	/// 是否启用断点续传
	bool bEnableResume;

	/// 下载超时时间（秒，最小 10）
	float DownloadTimeout;

	// == 存储配置 ==

	/// 本地 Pak 存储相对路径
	FString LocalPakDirectory;

	/// 是否自动清理旧版本
	bool bAutoCleanupOldVersions;

	// == 行为配置 ==

	/// 更新模式：Online 联机下载 / Local 本地拷贝
	EHotUpdateMode UpdateMode;

	/// 本地模式资源目录（手动拷贝的 latest.json / 版本目录或 manifest.json 所在目录）
	FString LocalSourceDirectory;

	/// 启动时自动检查更新
	bool bAutoCheckOnStartup;

	/// 检测到更新后自动开始下载
	bool bAutoDownload;

	// == 启动器配置 ==

	/// 热更启动地图完成后自动进入的主游戏地图路径（如 /Game/TopDown/Lvl_TopDown）
	FString TargetGameMap;

	/// 热更完成（无更新或应用成功）后是否自动进入 TargetGameMap
	bool bAutoEnterTargetMap;

private:
	explicit UHotUpdateSettings(bool bLoadConfig = true);
	UHotUpdateSettings(const UHotUpdateSettings&) = delete;
	UHotUpdateSettings& operator=(const UHotUpdateSettings&) = delete;

	void ResetToDefaults();
	void LoadOrCreate();
	void LoadFromFile(const FString& IniPath);
	FString BuildDefaultIniContent() const;

	FString ConfigFilePath;
};
