# 热更新插件快速迁移（含轻量启动地图）

本插件的轻量热更启动器完全自包含在插件目录内：UI 由纯 C++ 构建，地图零场景 Actor，不依赖游戏项目 C++ 模块、任何 UMG 蓝图或测试资产。

## 一、迁移到新项目步骤

### 1. 拷贝插件目录
将整个 `Plugins/HotUpdatePlugin` 目录复制到新项目的 `Plugins/` 下，同时确保新项目 `Plugins/` 下已启用依赖插件 `ControlFlows` 和 `AdvancedLoggingSystem`（`HotUpdate` 运行时模块依赖其 `ALS` 模块进行日志输出），重新生成项目文件并编译。

> 运行时日志经 AdvancedLoggingSystem 输出到 `LogALS`、ALS 文件日志（保存在 ALS 设置指定的目录，默认 `Saved/Logs/ALS`，需传入能获取 `World` 的 UObject 上下文时写入）以及游戏内 Logs Viewer（默认 `Ctrl+Shift+L` 或控制台命令 `alslogs` 打开）。控制台 `log LogHotUpdate <级别>` 仍可用于调整热更日志的过滤级别。ALS 参数在 Project Settings → Plugins → Advanced Logging System 中配置（对应 `DefaultGame.ini` 的 `[/Script/ALS.ALS_Settings]` 节）。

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
; UpdateMode=Online 走 HTTP 联机更新；UpdateMode=Local 直接读取并加载离线完整资源目录
UpdateMode=Online
bAutoCheckOnStartup=True
bAutoDownload=True

[Storage]
; Local 模式下：发布整理 Tab 生成的完整目录（根 manifest.json + <originVersion>/Paks/...）
LocalSourceDirectory="LocalHotUpdate"

[Launcher]
TargetGameMap="/Game/YourMainMap"
bAutoEnterTargetMap=True
```

- `TargetGameMap`：热更完成（无更新或补丁应用成功）后自动打开的正式游戏地图，也可以写短地图名（如 `Lvl_TopDown`）。
- `ManifestUrl`：联机模式只需配置 `latest.json` 入口地址。客户端按版本号、运行时平台和 `originVersion` 生成后续 URL，发布方式见 [Wiki](Wiki/PackagingAndUpdates.md#后续发布资源补丁)。
- `bAutoEnterTargetMap=True`：自动放行进入主地图；设为 `False` 时停留在启动页，由玩家点击“进入游戏”或上层蓝图接管。
- 若 `bAutoCheckOnStartup=False`，启动页保留“检查更新”按钮，由玩家点击或业务代码调用 `CheckForUpdate()`。
- 若 `bAutoDownload=False`，检测到更新后界面会出现“下载更新”按钮，点击后调用 `StartDownload()`。

### 4. 把启动地图加入打包列表
在 `Config/DefaultGame.ini` 的 `[/Script/UnrealEd.ProjectPackagingSettings]` 中确保包含插件地图（并保证你的 `TargetGameMap` 也在 `MapsToCook` 中）：

```ini
+MapsToCook=(FilePath="/HotUpdatePlugin/Maps/Start")
```

插件内 `HotUpdateAssetManager` 已强制将 `/HotUpdatePlugin/` 下的资源归入 **Chunk 0**，即使开启最小包模式也不会被分到需要热更下载的 chunk 中。

### 5. 接入基础包 staging 脚本

将原宿主的 `Build/AutomationScripts/StripExtraPakChunks.Automation.cs` 和对应 `.Automation.csproj` 复制到新宿主的 `Build/AutomationScripts/`。调整工程文件的 `EngineDir`，确保使用目标引擎的 AutomationTool 和 EpicGames.Core。完整包同样需要此脚本来生成并暂存 `HotUpdate/BasePackage.json`。基础包构建器自动传入 `-ScriptsForProject` 和 `-HotUpdateBasePackage`；最小包另外传入 `-MinimalPackage` 与输出目录。UE 5.9 通过 `CustomStagingHandler` 自动发现处理器，不要把它填进 `CustomStageCopyHandler`。

迁移后实际构建一次完整包和最小包，检查产物身份文件的版本、平台、最小包标记和必要容器列表，不能用 PIE 替代此检查。

## 二、启动流程与门控行为

1. `UHotUpdateManager::Initialize()` 先读取并固定首包身份，然后后台校验完整安装记录，再恢复整套挂载。加载启动地图及 UI 不会被长时间文件哈希阻塞。
2. `HotUpdatePlugin/Maps/Start` 由 `AHotUpdateStartGameMode` 创建 `UHotUpdateStartWidget`。UI 初次绑定立即读取阶段快照，随后跟踪校验、更新及回退进度。
3. 无更新或安装成功时，只有 `CanEnterGame()` 为真才允许自动/手动进入 `TargetGameMap`。更新失败保留失败原因；完整包可用首包或已验证更新手动进入。最小包必须补齐身份文件列出的必要资源且全套校验、挂载通过，才能离线进入。
4. 自定义蓝图入口也应先调用 `CanEnterGame()`。内置 `EnterTargetMap()` 本身有最终守卫。发布客户端缺少首包身份会阻止进入并提示重构；PIE 无身份时显式使用开发资源，此行为不构成打包验证。

安装路径、清单兼容规则与旧缓存处理见 [Wiki](Wiki/PackagingAndUpdates.md#安装记录与失败恢复)。

## 三、老项目清理（可选）

如果原项目使用旧的 `Content/Startup/Start.umap` 和 `Content/Startup/umg_hotupdate.uasset`：
- 切换到插件启动地图后，这两个旧资产不再被启动流程引用，确认无其他引用后可删除。
- 游戏模块里旧的 `Source/.../HotUpdateWidget.h/.cpp` 若只被旧 `umg_hotupdate` 使用，也可一并清理；新启动器完全不使用它。
