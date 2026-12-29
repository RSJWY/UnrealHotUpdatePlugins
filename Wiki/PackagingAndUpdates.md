# 从完整首包到资源热更新

第一次用热更工具打完整包，UE 会生成游戏 EXE、Pak 和其他运行文件，插件会额外保存一份资源清单。以后只改资源时，用这份清单打补丁，玩家打开已安装的游戏就能下载。完整首包也支持后续热更新。

## 第一次发布完整包

1. 在 UE 编辑器的 **HotUpdateEditor** 面板里构建基础版本，例如 `1.0.0`，关闭「最小包」模式。首次接入时，按 [迁移指南](../MIGRATION.md) 配置游戏的热更入口和服务器地址。
2. 把 `Saved/BaseVersionBuilds/1.0.0/Windows/` 整个目录作为 Windows 首包发布。以 `GameUpdate` 为例，玩家从这个目录运行 `GameUpdate.exe`。如果在工具里指定了其他输出目录，以实际配置为准。
   热更新工具会在 `Windows/GameUpdate/HotUpdate/HotUpdate.ini` 放入工程配置。工程里没有这个文件时，打包会生成默认配置，发布前可直接编辑包里的文件。
3. 保留同一版本、同一平台的 `Saved/HotUpdateVersions/1.0.0/Windows/filemanifest.json`。这份文件记录了发版时的资源，后面打补丁要用它做对比。

直接点 UE 的「打包项目」也能生成游戏。要走本文的补丁流程，首发时通过热更工具构建基础版本，让工具同时生成对应的 `filemanifest.json`。

## 后续发布资源补丁

1. 修改资源后，在热更工具里构建补丁，选 `1.0.0` 为基础版本，填写新的补丁版本，例如 `1.0.1`，并选择和首包一致的平台。工具会读取首包清单，找出新增或改动的资源并打包。
2. 将补丁版本目录里的 `manifest.json` 和 `Paks/` 发布到服务器，再更新服务器的 `latest.json`，让该平台指向新的 `manifest.json`。默认补丁输出位置为 `Saved/HotUpdateVersions/<补丁版本>/<平台>/`。
3. 启用了联机热更的客户端会从配置的 `latest.json` 找到补丁，下载并挂载所需的 Pak。玩家可以继续用原来的 EXE。C++ 或其他需要替换游戏程序的更新，需要发布新版客户端。

如果玩家装的完整包还是 `1.0.0`，打 `1.0.2` 时可以继续以 `1.0.0` 为基准。这样 `1.0.2` 补丁覆盖相对 `1.0.0` 的资源变化，刚装好 `1.0.0` 的玩家也能直接更新到 `1.0.2`。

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
| 补丁 `Paks/` | 发布到服务器，供客户端下载的资源包。 |

## 开启最小包时会怎样

最小包模式用于缩小第一次安装的体积。UE 先构建各个 Chunk。项目通过 `StripExtraPakChunks` 暂存脚本把 `pakchunk1` 及之后的包移到 `Saved/HotUpdateVersions/<基础版本>/<平台>/Paks/`，首包保留 `pakchunk0`。这些移出的包和该版本的 `manifest.json` 一起部署，供首次进入游戏时下载。

默认首包仍输出到 `Saved/BaseVersionBuilds/<基础版本>/<平台>/`。其他宿主项目使用最小包模式时，也需要接入对应的 UAT 暂存脚本。走 UE 的普通打包入口时，默认不会执行这一步搬运。

## 对照 Unity Addressables

两者都需要保留首发时的资源记录。Unity Addressables 用 `addressables_content_state.bin` 作为后续内容构建的基准，发布更新后的 AssetBundle 和 Catalog。这个插件用 `filemanifest.json` 计算差异，发布补丁 Pak 和运行时清单。[Unity Addressables 文档](https://docs.unity3d.com/ja/Packages/com.unity.addressables%401.20/api/UnityEditor.AddressableAssets.Build.ContentUpdateScript.html)
