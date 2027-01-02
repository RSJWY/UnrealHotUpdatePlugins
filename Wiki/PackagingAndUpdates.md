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

1. 修改资源后，在热更工具里构建补丁，选择直接构建基准，填写新的补丁版本，并选择和首包一致的平台。每个版本目录仍只包含本版本新产生的 Pak / IoStore 文件，不复制引用链上的历史文件。
2. 新 `manifest.json` 是完整、扁平的运行集合：继承直接基准清单的 Patch 容器，再追加本版本容器。每个容器的 `originVersion` 只表示文件来源版本，不参与版本比较或挂载顺序。
3. 打开独立的 **发布整理** Tab，选择已注册的目标版本、平台和空输出目录，再按需生成联机或离线目录。整理器从版本注册表找到每个来源版本的真实构建目录，校验源文件、复制文件并校验输出文件；不会清空或覆盖非空目录。
4. 联机客户端下载缺失文件并复用已有文件，全部校验通过后按 manifest `containers` 数组顺序整体挂载。玩家可以继续使用原来的 EXE；C++ 或其他需要替换游戏程序的更新仍需要发布新版客户端。

所选基准版本和平台必须与 `filemanifest.json` 中的 `version.version`、`version.platform` 一致，版本号需为合法的 1–4 段数字。构建会在编译和 Cook 前检查源记录、原始首包关联及容器信息。重复键、同一包的两种写法（如 `/Game/Map` 和 `/Game/Map.umap`）或不完整的 IoStore 配套文件记录会阻止构建。完整首包的 `containers` 可以是空数组，但不能省略。每个历史容器的 `originVersion` 必须在原始首包与所选基准版本之间（含两端）。遇到错误请重新选择对应平台的原始文件清单，不要手改历史版本。

**版本比较和打补丁对输入的要求不同。** 只有 `files` 或旧式 `assets` 记录的清单仍可用于版本比较，但缺少必要身份或容器信息时不能作为构建基准。旁边的 `BuildInfo/SourceSnapshot.json` 是可选的开发侧历史记录。缺失时按主清单比较哈希；扩展损坏、版本过高或与主清单不匹配时会警告并回退，历史依赖标为未知。读取不会回写这两个文件。当前正式打包不自动生成扩展，也不要把 `BuildInfo/` 上传给客户端。

「版本比较」按键列出新增、修改、删除和未变化的资源。未记录版本号时显示「基准（版本未知）」或「目标（版本未知）」，不再拿文件路径当版本号。这里的「删除」只表示**旧清单有、目标清单没有**，也可能是收集目录、白名单或排除规则变了。请先核对原范围；历史比较结果不能证明磁盘文件已删除，也不表示补丁能从客户端移除旧容器里的资源。

### Pak 和 IoStore

基础版本跟随 UE 项目打包设置中的 **Use Io Store**。构建 UE 资产补丁时，在「更新版本」里选择和首包一致的格式。命令行构建 IoStore 补丁时传入 `-iostore`。如果基准清单记录了首包的资源格式，工具会检查两者是否一致。

| 补丁内容 | `Paks/` 下需要一起发布的文件 |
| --- | --- |
| 传统 Pak | `Patch_<版本>_P.pak` |
| IoStore，含地图、材质等 UE 资产 | 同名的 `.pak`、`.utoc`、`.ucas`。客户端挂载 `.pak` 时，UE 会加载旁边的 IoStore 文件。 |
| 只有 JSON、TXT 等非资产文件 | `Patch_<版本>_P.pak`，两种首包都能读取。 |

IoStore 首包需要随游戏发布 UAT 生成的 `global.utoc` 和 `global.ucas`。IoStore 补丁沿用首包的全局容器。工具将补丁 Cook 产物保存在 `Saved/HotUpdateBuild/IoStoreCook/<平台>/`，跳过 Cook 时会从那里取文件。首次用此格式构建补丁时至少要执行一次 Cook。

`manifest.json` 的 `containers` 记录每个容器所需文件的相对路径、大小和哈希。最小首包如果生成了额外的 `.ucas` 分区或 Pak 签名文件，也需随对应容器发布。服务器保留目标清单引用的全部来源版本文件。

### 发布整理：联机目录

联机整理结果只包含目标 manifest 的引用闭包，不包含无关历史版本：

```text
<发布根目录>/
├── latest.json
├── <来源版本 A>/<运行时平台>/Paks/...
├── <来源版本 B>/<运行时平台>/Paks/...
└── <目标版本>/<运行时平台>/manifest.json
```

`latest.json` 默认只写版本号：

```json
{
  "version": "1.1.1"
}
```

客户端使用 `FPlatformProperties::PlatformName()` 生成 `<根目录>/<version>/<平台>/manifest.json`，再按 `<根目录>/<originVersion>/<平台>/<文件相对路径>` 下载文件。Android 构建源目录可以包含纹理格式后缀，整理后的联机目录使用运行时平台名。

`ResourceBaseUrl`、平台 `manifestUrl` 和根据目录后缀猜历史版本的旧规则已移除。同一 `originVersion + 文件相对路径` 发布后必须不可变；修订文件必须生成新的资源版本，不能覆盖旧来源文件。

联机回滚不需要额外授权：将 `latest.json` 的 `version` 直接设为目标旧版本即可。客户端按目标 manifest 复用本地哈希匹配的旧文件，只下载缺失文件；回滚同样经过完整校验和原子切换。回滚目标的 `baseVersion` 和平台仍必须与当前首包匹配，资源版本不得低于首包基础版本，目标 manifest 及其完整引用文件必须保留。

### 发布整理：离线完整目录

离线整理结果是客户端直接读取的完整资源目录，不是服务器目录镜像：

```text
<离线目录>/
├── manifest.json
├── <来源版本 A>/Paks/...
└── <来源版本 B>/Paks/...
```

将 `[Storage] LocalSourceDirectory` 指向该目录或其中的 `manifest.json`，并设置 `[Behavior] UpdateMode=Local`。客户端直接按 `<离线根目录>/<originVersion>/<文件相对路径>` 校验并挂载，不复制到联机缓存、不写安装记录、不下载、不更新，也不支持回退。

离线启动会检查首包身份、平台、最小包必要容器和全部文件的大小及 SHA-1。任何文件缺失、同大小篡改、IoStore 附属文件缺失或挂载失败都会拒绝进入游戏；完整首包不能绕过离线校验失败。

| 文件 | 用途 |
| --- | --- |
| `filemanifest.json` | 开发时保留，用来和当前资源对比。 |
| `manifest.json` | 完整运行集合，记录每个容器的来源版本、文件路径、大小和 SHA-1。 |
| `latest.json` | 联机固定入口，只通过 `version` 选择目标资源版本；目标低于当前已安装版本时直接回滚。 |
| `Paks/` | 按 `originVersion` 存放的不可变容器文件。 |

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

启动会在后台校验完整安装清单中的 Pak、Utoc、Ucas、分区和附属文件，逐一检查大小及哈希，再在游戏线程恢复整套挂载。同版本文件缺失或同大小内容损坏也会生成修复下载。联网失败仍保留失败结果；允许进入不代表更新检查成功。最小包不要求每次启动取得服务器最新版，本功能没有新增服务器强更规则。`UpdateMode=Local` 表示离线完整目录直读直挂，其校验失败不适用首包回退。

启动 UI 可显示本地校验、恢复、获取入口/清单、差异分析、传输、完整更新校验、安装提交和本地回退。文件校验有真实计数，无确定总量时显示忙碌提示。侧栏区分基础版本、当前可运行资源版本和来源最新版本；尚未获取显示未知。UI 重新绑定时立即读取 `GetStageSnapshot()`，也可监听 `OnStageChanged`。自动安装不会显示“等待确认”，本地已读取的清单不会重复显示远程获取阶段，暂停/取消会保持真实状态。蓝图自定义入口应查询 `CanEnterGame()`；内置 `EnterTargetMap()` 同样执行最终守卫。

缺失首包身份的发布客户端采取保守阻止行为。PIE/编辑器开发环境在没有该文件时明确使用项目版本及编辑器资源，这只能验证开发流程，不能证明最小包已补齐。

`ApplyUpdate()` 现在异步执行完整校验；返回 `true` 只表示已受理，最终结果使用 `OnApplyComplete` 或 `Success` 状态判断。原有 `OnDownloadComplete` 中主动调用应用的方式仍受支持。

## 安装记录与失败恢复

本地安装缓存以配置的 `LocalPakDirectory` 为根，默认 `Saved/HotUpdate/`：

- `Files/<originVersion>/<文件相对路径>`：所有安装共享的不可变文件池。同一来源文件只保存一份，更新和回滚不会为新的 InstallId 复制整套资源。
- `Records/<单调递增序号>_<唯一 ID>.json`：一次提交包含资源版本、首包关联和完整清单。`installId` 只标识提交顺序，不再对应独立文件目录。临时 `.tmp` 不参与启动选择。

缺失文件直接下载到 `Files` 目标路径旁的临时文件，单文件校验后重命名。完整目标集合校验、挂载并成功写入安装记录后，才宣布成功。失败会撤销新挂载并恢复之前的资源；无法恢复挂载时要求重启修复，不放行混合资源。启动按提交顺序从新到旧尝试记录，因此回滚后重启不会错误选择版本号更高的旧记录。

自动清理保留当前安装和上一套已验证安装记录的引用并集，只删除不再被两者引用的来源版本目录。相同历史文件始终只有一份；当前和上一套各自独有的大文件仍需同时保留。离线完整目录不参与这套缓存和清理流程。

## 对照 Unity Addressables

两者都需要保留首发时的资源记录。Unity Addressables 用 `addressables_content_state.bin` 作为后续内容构建的基准，发布更新后的 AssetBundle 和 Catalog。这个插件用 `filemanifest.json` 计算差异，发布补丁 Pak 和运行时清单。[Unity Addressables 文档](https://docs.unity3d.com/ja/Packages/com.unity.addressables%401.20/api/UnityEditor.AddressableAssets.Build.ContentUpdateScript.html)
