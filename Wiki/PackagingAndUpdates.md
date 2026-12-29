# 从完整首包到资源热更新

第一次用热更工具打完整包，UE 会生成游戏 EXE、Pak 和其他运行文件，插件会额外保存一份资源清单。以后只改资源时，用这份清单打补丁，玩家打开已安装的游戏就能下载。完整首包也支持后续热更新。

## 第一次发布完整包

1. 在 UE 编辑器的 **HotUpdateEditor** 面板里构建基础版本，例如 `1.0.0`，关闭「最小包」模式。首次接入时，按 [迁移指南](../MIGRATION.md) 配置游戏的热更入口和服务器地址。
2. 把 `Saved/HotUpdateBuild/Base/1.0.0/Windows/` 整个目录作为 Windows 首包发布。以 `GameUpdate` 为例，玩家从这个目录运行 `GameUpdate.exe`。如果在工具里指定了其他输出目录，以实际配置为准。
   热更新工具会在 `Windows/GameUpdate/HotUpdate/HotUpdate.ini` 放入工程配置。工程里没有这个文件时，打包会生成默认配置，发布前可直接编辑包里的文件。
3. 保留同一版本、同一平台的 `Saved/HotUpdateBuild/Versions/1.0.0/Windows/filemanifest.json`。这份文件记录了发版时的资源，后面打补丁要用它做对比。

直接点 UE 的「打包项目」也能生成游戏。要走本文的补丁流程，首发时通过热更工具构建基础版本，让工具同时生成对应的 `filemanifest.json`。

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

默认首包输出到 `Saved/HotUpdateBuild/Base/<基础版本>/<平台>/`。其他宿主项目使用最小包模式时，也需要接入对应的 UAT 暂存脚本。走 UE 的普通打包入口时，默认不会执行这一步搬运。

## 对照 Unity Addressables

两者都需要保留首发时的资源记录。Unity Addressables 用 `addressables_content_state.bin` 作为后续内容构建的基准，发布更新后的 AssetBundle 和 Catalog。这个插件用 `filemanifest.json` 计算差异，发布补丁 Pak 和运行时清单。[Unity Addressables 文档](https://docs.unity3d.com/ja/Packages/com.unity.addressables%401.20/api/UnityEditor.AddressableAssets.Build.ContentUpdateScript.html)
