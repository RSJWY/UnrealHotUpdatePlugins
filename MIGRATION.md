# 热更新插件快速迁移（含轻量启动地图）

本插件的轻量热更启动器完全自包含在插件目录内：UI 由纯 C++ 构建，地图零场景 Actor，不依赖游戏项目 C++ 模块、任何 UMG 蓝图或测试资产。

## 一、迁移到新项目只需 4 步

### 1. 拷贝插件目录
将整个 `Plugins/HotUpdatePlugin` 目录复制到新项目的 `Plugins/` 下，重新生成项目文件并编译。

### 2. 设置启动地图为插件内置启动地图
在 `Config/DefaultEngine.ini` 的 `[/Script/EngineSettings.GameMapsSettings]` 中：

```ini
GameDefaultMap=/HotUpdatePlugin/Maps/Start.Start
```

> 不建议把热更相关的地图、GameMode 或业务资源硬引用到 `GameInstance`、原生 `GameMode/PlayerController` 默认属性中；主游戏资源在热更完成前不要加载。

### 3. 设置目标主地图与服务器地址
运行时配置统一放在独立的散文件 `HotUpdate/HotUpdate.ini` 中（不走 `DefaultGame.ini` / Project Settings，不会被打入 pak）：

- **路径**：优先为 `FPaths::ProjectDir()/HotUpdate/HotUpdate.ini`（编辑器下为 `<工程根>/HotUpdate/HotUpdate.ini`，Windows 打包后为 `<包根>/<项目名>/HotUpdate/HotUpdate.ini`）。
- **Windows 首包**：通过热更新工具构建时，产物会包含工程的 `HotUpdate/HotUpdate.ini`。工程里缺少该文件时，构建器会在产物目录生成默认配置。
- **自动创建与绝不覆写**：首次运行读取配置时，如果主路径和回退路径（`ProjectSavedDir()/HotUpdate/HotUpdate.ini`，用于安装目录无写权限的情况）都不存在该文件，会按内置默认值自动创建一次；此后每次启动**只读不写**，手动删除该文件可在下次启动重新生成默认值。修改后重启游戏生效。
- 可以先启动一次让插件生成完整 ini，再编辑其中的 `[Server]` 与 `[Launcher]` 节：

```ini
[Server]
ManifestUrl="http://your-server/hotpatch/latest.json"

[Behavior]
; UpdateMode=Online 走 HTTP 联机更新；UpdateMode=Local 读取 LocalSourceDirectory 手动拷贝的热更资源
UpdateMode=Online
bAutoCheckOnStartup=True
bAutoDownload=True

[Storage]
; Local 模式下：手动拷贝的目录（含 latest.json + <版本>/<平台>/manifest.json 与 Paks，或单份 manifest.json 目录）
LocalSourceDirectory="LocalHotUpdate"

[Launcher]
TargetGameMap="/Game/YourMainMap"
bAutoEnterTargetMap=True
```

- `TargetGameMap`：热更完成（无更新或补丁应用成功）后自动打开的正式游戏地图，也可以写短地图名（如 `Lvl_TopDown`）。
- `ManifestUrl`：联机模式只需配置这个入口地址。清单和补丁放在同一版本目录，发布方式见 [Wiki](Wiki/PackagingAndUpdates.md#配置联机发布地址)。
- `bAutoEnterTargetMap=True`：自动放行进入主地图；设为 `False` 时停留在启动页，由玩家点击“进入游戏”或上层蓝图接管。
- 若 `bAutoCheckOnStartup=False`，启动界面会自己发起一次 `CheckForUpdate()`，无需手动触发。
- 若 `bAutoDownload=False`，检测到更新后界面会出现“下载更新”按钮，点击后调用 `StartDownload()`。

### 4. 把启动地图加入打包列表
在 `Config/DefaultGame.ini` 的 `[/Script/UnrealEd.ProjectPackagingSettings]` 中确保包含插件地图（并保证你的 `TargetGameMap` 也在 `MapsToCook` 中）：

```ini
+MapsToCook=(FilePath="/HotUpdatePlugin/Maps/Start")
```

插件内 `HotUpdateAssetManager` 已强制将 `/HotUpdatePlugin/` 下的资源归入 **Chunk 0**，即使开启最小包模式也不会被分到需要热更下载的 chunk 中。

## 二、启动流程与门控行为

1. `UHotUpdateManager::Initialize()` 在 GameInstance 初始化阶段同步挂载本地已下载补丁（早于 `LoadMap(GameDefaultMap)`）。
2. 随后加载极轻的 `HotUpdatePlugin/Maps/Start`（0 个场景 Actor），由 `AHotUpdateStartGameMode` 直接创建 `UHotUpdateStartWidget`。
3. 启动界面监听热更结果：
   - 无更新（`VersionCheckComplete` 且 `bHasUpdate=false`）：等待 0.2s 让 Flow 收尾后打开 `TargetGameMap`。
   - 有更新并应用成功（`ApplyComplete(true)`，此时补丁 Pak 已挂载并写入版本文件）：等待 0.2s 后打开 `TargetGameMap`。
   - 失败或网络异常：停留在启动页提示错误，提供“重新检查”“进入游戏”按钮，不会误把未完成热更当成最新版本。

## 三、老项目清理（可选）

如果原项目使用旧的 `Content/Startup/Start.umap` 和 `Content/Startup/umg_hotupdate.uasset`：
- 切换到插件启动地图后，这两个旧资产不再被启动流程引用，确认无其他引用后可删除。
- 游戏模块里旧的 `Source/.../HotUpdateWidget.h/.cpp` 若只被旧 `umg_hotupdate` 使用，也可一并清理；新启动器完全不使用它。
