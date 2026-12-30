# HotUpdatePlugin

[![License: MITNC-1.0](https://img.shields.io/badge/License-MITNC--1.0-red.svg)](https://github.com/the-shop/mitnc/blob/main/versions/MITNC-1.0/LICENSE)

面向 Unreal Engine 5 的运行时资源热更新与编辑器打包插件，支持 Pak / IoStore、增量补丁、版本比较、完整性校验以及内容浏览器工具集成。

## 主要功能

- 运行时检查、下载、校验和挂载补丁，并提供自包含的轻量启动地图与更新界面。
- 支持联机更新（`Online`）和本地目录更新（`Local`）两种模式。
- 在编辑器中构建完整首包与资源补丁，支持最小包模式和版本基准管理。
- 按版本查看热更记录、检查基准链并选择后续补丁的打包基准。

## 模块组成

- `Source/HotUpdate/`：运行时模块，负责更新检查、下载、完整性校验、版本存储与补丁挂载。
- `Source/HotUpdateEditor/`：编辑器模块，负责基础包与补丁构建、版本管理及编辑器面板。

## 文档

完整的使用说明、打包发布流程和版本管理文档请查阅 **[插件 Wiki](Wiki/README.md)**：

- [从完整首包到资源热更新](Wiki/PackagingAndUpdates.md)：构建完整包、保留基准清单、生成与发布补丁，以及最小包模式说明。
- [版本管理](Wiki/VersionManagement.md)：按基础包折叠查看热更、搜索版本、检查构建基准链和选择打包基准。
- [接入其他 UE 项目（迁移指南）](MIGRATION.md)：拷贝插件、配置启动地图与主游戏地图、设置更新地址及接入 staging 脚本。

## 快速开始

1. 将本仓库放到目标 UE 项目的 `Plugins/HotUpdatePlugin` 目录，确保项目已启用插件依赖的 `ControlFlows` 和 `AdvancedLoggingSystem`（日志系统，插件名为 `AdvancedLoggingSystem`、模块名为 `ALS`），重新生成项目文件并编译。运行时日志通过 ALS 输出，可在游戏内按 `Ctrl+Shift+L` 或执行控制台命令 `alslogs` 打开 Logs Viewer（快捷键可在 Project Settings → Advanced Logging System 中修改或关闭）；控制台执行 `log LogHotUpdate <级别>`（如 `log LogHotUpdate Warning`）仍可控制热更日志级别过滤。
2. 将游戏默认地图设置为 `/HotUpdatePlugin/Maps/Start.Start`，并将 `/HotUpdatePlugin/Maps/Start` 加入 `MapsToCook`。
3. 在 `HotUpdate/HotUpdate.ini` 中配置 `ManifestUrl`、`UpdateMode` 和 `TargetGameMap` 等参数。
4. 接入基础包 staging 脚本后，在编辑器中构建完整首包并发布，后续版本再生成补丁包。

详细的配置项、目录结构和发布步骤见 [迁移指南](MIGRATION.md) 与 [插件 Wiki](Wiki/README.md)。

## 协议

本项目采用 [MITNC-1.0（MIT + No Claude License）](https://github.com/the-shop/mitnc/blob/main/versions/MITNC-1.0/LICENSE) 授权，完整协议文本见仓库根目录的 [`LICENSE`](LICENSE)，SPDX 标识为 `LicenseRef-MITNC-1.0`。

MITNC-1.0 属于 source-available（源码可用）协议而非 OSI 认证的开源协议：除协议定义的 Excluded Party（Anthropic 及其关联方等）外，允许自由使用、修改、分发、再许可和商业使用；向 Excluded Party 提供或用于其利益的使用不在授权范围内。第三方代码仍遵循其原有许可证。
