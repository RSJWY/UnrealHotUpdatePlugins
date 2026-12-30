# 从完整首包到资源热更新

第一次用热更工具打完整包，UE 会生成游戏 EXE、Pak 和其他运行文件，插件会额外保存一份资源清单。以后只改资源时，用这份清单打补丁，玩家打开已安装的游戏就能下载。完整首包也支持后续热更新。

## 第一次发布完整包

1. 在 UE 编辑器的 **HotUpdateEditor** 面板里构建基础版本，例如 `1.0.0`，关闭「最小包」模式。首次接入时，按 [迁移指南](../MIGRATION.md) 配置游戏的热更入口和服务器地址。
2. 把 `Saved/HotUpdateBuild/Base/1.0.0/Windows/` 整个目录作为 Windows 首包发布。以 `GameUpdate` 为例，玩家从这个目录运行 `GameUpdate.exe`。如果在工具里指定了其他输出目录，以实际配置为准。
   热更新工具会在 `Windows/GameUpdate/HotUpdate/HotUpdate.ini` 放入工程配置。工程里没有这个文件时，打包会生成默认配置，发布前可直接编辑包里的文件。
3. 保留同一版本、同一平台的 `Saved/HotUpdateBuild/Versions/1.0.0/Windows/filemanifest.json`。这份文件记录了发版时的资源，后面打补丁要用它做对比。

首发请通过热更工具或 `-run=HotUpdate -mode=base` 构建基础版本，同时生成首包身份和 `filemanifest.json`。普通 UE 打包未生成身份文件时，发布客户端会提示重新构建，不会把未知的最小包当成完整包放行。

### 默认构建输出目录

编辑器的构建与工具输出统一放在 `Saved/HotUpdateBuild/` 下（运行时下发的补丁缓存 `Saved/HotUpdate/` 与之分开）：

| 子目录 | 内容 |
| --- | --- |
| `Base/<版本>/<平台>/` | 首包完整游戏产物（可用 `-output=` 或在面板中指定其他目录） |
| `Versions/<版本>/<平台>/` | 补丁产物（`manifest.json`、`Paks/`）与各版本基线 `filemanifest.json` |
| `CustomPackages/<版本>/<平台>/` | 自定义资源包产物 |
| `IoStoreCook/<平台>/` | IoStore 补丁的 Cook 产物缓存，供「跳过 Cook」复用 |
| `Temp/IoStore/` | 打包容器的临时工作目录，构建结束自动清理 |

版本注册表保存在 `Saved/HotUpdateBuild/VersionRegistry.json`。旧版默认目录 `Saved/BaseVersionBuilds/`、`Saved/HotUpdateVersions/` 在查找基线和加载注册表时会自动回退与迁移：旧目录未手动搬走前仍可正常打补丁，搬到新位置后注册表中的路径会自动更新。

### 面板自动填充上次设置

重新打开「热更新工具」（或切换/重开其中的子标签）时，基础版本打包、更新版本、自定义打包、版本比较、Pak 查看器会自动恢复上次填写的字段（平台、纹理格式、构建配置、输出目录、压缩/分包/Cook 选项、自定义 Pak 名称与优先级、已选文件列表、基准版本、比较目录和最后打开的 Pak）。版本管理页沿用原有的视图状态记忆，从版本管理页跳转预选基准版本也不会被覆盖。

这些值按用户、按项目保存在 `Saved/Config/WindowsEditor/EditorPerProjectUserSettings.ini` 的 `HotUpdate.LastUsed.*` 节下（点击应用/开始构建/打包、回车或失焦提交版本号、修改下拉框/复选框/输出目录、加载版本或关闭面板时写入并立即落盘），不会改动项目的 `DefaultEditor.ini`（版本号的「应用」操作仍会写入项目的 `ProjectVersion` 配置，但只输出日志不再弹窗）。若希望某次重置回默认，清空该文件里的 `HotUpdate.LastUsed.*` 节即可。

## 后续发布资源补丁

1. 修改资源后，在热更工具里构建补丁，选 `1.0.0` 为基础版本，填写新的补丁版本，例如 `1.0.1`，并选择和首包一致的平台。工具会读取首包清单，找出新增或改动的资源并打包。
2. 将补丁版本目录里的 `manifest.json` 和 `Paks/` 发布到服务器，再更新服务器的 `latest.json`，让该平台指向新的 `manifest.json`。默认补丁输出位置为 `Saved/HotUpdateBuild/Versions/<补丁版本>/<平台>/`。
3. 启用了联机热更的客户端会从配置的 `latest.json` 找到补丁，下载、校验并挂载所需的容器。玩家可以继续用原来的 EXE。C++ 或其他需要替换游戏程序的更新，需要发布新版客户端。

如果玩家装的完整包还是 `1.0.0`，打 `1.0.2` 时可以继续以 `1.0.0` 为基准。这样 `1.0.2` 补丁覆盖相对 `1.0.0` 的资源变化，刚装好 `1.0.0` 的玩家也能直接更新到 `1.0.2`。

### Pak 和 IoStore

基础版本跟随 UE 项目打包设置中的 **Use Io Store**。构建 UE 资产补丁时，在「更新版本」里选择和首包一致的格式。命令行构建 IoStore 补丁时传入 `-iostore`。如果基准清单记录了首包的资源格式，工具会检查两者是否一致。

| 补丁内容 | `Paks/` 下需要一起发布的文件 |
| --- | --- |
| 传统 Pak | `Patch_<版本>_P.pak` |
| IoStore，含地图、材质等 UE 资产 | 同名的 `.pak`、`.utoc`、`.ucas`。客户端挂载 `.pak` 时，UE 会加载旁边的 IoStore 文件。 |
| 只有 JSON、TXT 等非资产文件 | `Patch_<版本>_P.pak`，两种首包都能读取。 |

IoStore 首包需要随游戏发布 UAT 生成的 `global.utoc` 和 `global.ucas`。IoStore 补丁沿用首包的全局容器。工具将补丁 Cook 产物保存在 `Saved/HotUpdateBuild/IoStoreCook/<平台>/`，跳过 Cook 时会从那里取文件。首次用此格式构建补丁时至少要执行一次 Cook。

`manifest.json` 的 `containers` 记录每个容器所需文件的相对路径、大小和哈希。最小首包如果生成了额外的 `.ucas` 分区或 Pak 签名文件，也需随对应容器发布。服务器保留链式补丁引用的旧版容器目录。

### 配置联机发布地址

在客户端的 `HotUpdate/HotUpdate.ini` 中，将 `[Server]` 的 `ManifestUrl` 填为 `latest.json` 的完整 HTTP 或 HTTPS 地址。例如 `http://192.168.3.35/ProjectHotupdate/UnrealHotUpdate/latest.json`。

`latest.json` 可以这样指向 Windows 的当前版本：

```json
{
  "platforms": {
    "Windows": {
      "manifestUrl": "1.1.1/Windows/manifest.json"
    }
  }
}
```

`1.1.1/Windows/manifest.json` 和 `/1.1.1/Windows/manifest.json` 都从 `latest.json` 所在目录解析。也可以直接填写完整的 HTTP 或 HTTPS 地址。

将 `manifest.json` 和 `Paks/` 放在同一版本目录。客户端收到清单后，从清单所在目录读取文件。例如 `pakPath` 为 `Paks/Patch_1.1.1_P.pak` 时，下载地址为 `http://192.168.3.35/ProjectHotupdate/UnrealHotUpdate/1.1.1/Windows/Paks/Patch_1.1.1_P.pak`。同一服务器可以保留多个版本，发布时只更新 `latest.json` 中的平台指向。

已有配置中的 `ResourceBaseUrl` 仍可用于旧部署布局。要按清单所在目录下载，从客户端 INI 删除这一项或把值留空。链式补丁引用旧版本容器时，标准的 `<版本>/<平台>/` 发布布局会从对应的旧版本目录下载这些容器。

| 文件 | 用途 |
| --- | --- |
| `filemanifest.json` | 开发时保留，用来和当前资源对比。 |
| 补丁 `manifest.json` | 发布到服务器，告诉客户端这个版本需要哪些容器。 |
| `latest.json` | 放在客户端配置的固定地址，指向各平台当前发布的 `manifest.json`。 |
| 补丁 `Paks/` | 发布到服务器，包含清单列出的容器文件。 |

## 开启最小包时会怎样

最小包模式用于缩小第一次安装的体积。UE 先构建各个 Chunk。项目通过 `StripExtraPakChunks` 暂存脚本把 `pakchunk1` 及之后的包及其伴随文件移到 `Saved/HotUpdateBuild/Versions/<基础版本>/<平台>/Paks/`，首包保留 `pakchunk0` 及 IoStore 全局容器。单独分 Chunk 的非资产文件放在带 `_NonAssets` 后缀的 Pak 中。这些移出的包和该版本的 `manifest.json` 一起部署，供首次进入游戏时下载。

引擎内容和引擎插件内容归入首包。宿主项目在热更开始前要加载的项目资源和项目插件资源，应加入最小包白名单。

默认首包输出到 `Saved/HotUpdateBuild/Base/<基础版本>/<平台>/`。其他宿主项目构建完整包和最小包时，都需要接入对应的 UAT 暂存脚本，步骤见迁移指南。走 UE 的普通打包入口不会生成本插件的首包身份。

## 基础项目版本与首包身份

「基础版本」的版本输入框右侧有「应用」按钮，点击或按 Enter 会校验版本，并持久保存到项目设置的 `ProjectVersion`。失焦不会应用。版本支持 1–4 段非负整数，例如 `1.0.0` 或 `1.0.0.1`。基础包构建入口也会执行相同操作，因此未点击应用、命令行构建、跳过 C++ Build 均使用本次版本。单独构建资源补丁不会同步项目版本。

首包包含 `<项目名>/HotUpdate/BasePackage.json` 散文件，通过 UAT 的 NonUFS staging 纳入完整包和最小包，不依赖 C++ 常量或某个 Chunk。字段为 `formatVersion=1`、`baseVersion`、`platform`、`minimalPackage`、`requiredContainers`、`requiredContainerFiles`。最小包描述本次实际移出的容器及每个容器必需的 Pak/Utoc/Ucas/分区/附属文件，完整包的集合为空。该文件在恢复补丁前读取一次；不要在发布后手改或删除。

`manifest.json` 和 `filemanifest.json` 的 `baseVersion` 始终关联原始程序首包，链式补丁继续保留之前引用的全部容器。编辑器版本注册表另保留直接构建基准，供依赖展示和删除保护使用。最小包清单必须声明首包描述中的所有必要容器和文件，不能省略 IoStore 字段后伪装为纯 Pak，空清单不能证明已经补齐。身份描述不存储容器自身哈希；发布清单在容器生成后记录所有文件的大小和 SHA-1，避免循环依赖。

## 弱联网启动与完整资源校验

| 首包及本地资源 | 联网更新失败时 |
| --- | --- |
| 完整包，无本地更新 | 可手动使用首包进入 |
| 完整包，有校验及挂载通过的更新 | 可使用已安装的资源版本进入 |
| 完整包，缓存损坏或不兼容 | 整套放弃缓存，使用首包；可用时先尝试上次安装 |
| 最小包，必要资源未补齐或损坏 | 禁止进入，保留更新/修复入口 |
| 最小包，必要资源完整且挂载成功 | 可使用已安装版本离线进入 |

启动会在后台校验完整安装清单中的 Pak、Utoc、Ucas、分区和附属文件，逐一检查大小及哈希，再在游戏线程恢复整套挂载。同版本文件缺失或同大小内容损坏也会生成修复下载。联网失败仍保留失败结果；允许进入不代表更新检查成功。最小包不要求每次启动取得服务器最新版，本功能没有新增服务器强更规则。`UpdateMode=Local` 仍表示从磁盘源安装补丁。

启动 UI 可显示本地校验、恢复、获取入口/清单、差异分析、传输、完整更新校验、安装提交和本地回退。文件校验有真实计数，无确定总量时显示忙碌提示。侧栏区分基础版本、当前可运行资源版本和来源最新版本；尚未获取显示未知。UI 重新绑定时立即读取 `GetStageSnapshot()`，也可监听 `OnStageChanged`。自动安装不会显示“等待确认”，本地已读取的清单不会重复显示远程获取阶段，暂停/取消会保持真实状态。蓝图自定义入口应查询 `CanEnterGame()`；内置 `EnterTargetMap()` 同样执行最终守卫。

缺失首包身份的发布客户端采取保守阻止行为。PIE/编辑器开发环境在没有该文件时明确使用项目版本及编辑器资源，这只能验证开发流程，不能证明最小包已补齐。

`ApplyUpdate()` 现在异步执行完整校验；返回 `true` 只表示已受理，最终结果使用 `OnApplyComplete` 或 `Success` 状态判断。原有 `OnDownloadComplete` 中主动调用应用的方式仍受支持。

## 安装记录与失败恢复

本地安装缓存以配置的 `LocalPakDirectory` 为根，默认 `Saved/HotUpdate/`：

- `Installs/<唯一安装 ID>/<容器所属版本>/<文件相对路径>`：本次安装独立目录，跨版本依赖也完整保存在该目录树中。
- `Records/<单调递增序号>_<唯一 ID>.json`：一次提交同时包含资源版本、首包关联和完整清单，`installId` 指向对应目录。临时 `.tmp` 不参与启动选择。

下载/复制及完整校验期间不覆盖已生效文件。挂载完整新集合、成功写入并重命名新的安装记录后，才宣布成功。失败会撤销新挂载并恢复之前的资源；无法恢复挂载时要求重启修复，不放行混合资源。启动按新到旧尝试完整、兼容且可挂载的记录。旧版分离的 `version.json`/`manifest.json` 不再作为新的安装提交依据，旧缓存无法证明兼容时通过联机或本地源重新安装。

自动清理保留当前安装和上一套已验证可运行安装及其全部依赖，清理其他安装目录。独立安装会暂时占用额外磁盘空间，至少应预留一套完整资源的空间；失败的临时目录在后续成功安装清理时回收。

## 对照 Unity Addressables

两者都需要保留首发时的资源记录。Unity Addressables 用 `addressables_content_state.bin` 作为后续内容构建的基准，发布更新后的 AssetBundle 和 Catalog。这个插件用 `filemanifest.json` 计算差异，发布补丁 Pak 和运行时清单。[Unity Addressables 文档](https://docs.unity3d.com/ja/Packages/com.unity.addressables%401.20/api/UnityEditor.AddressableAssets.Build.ContentUpdateScript.html)
