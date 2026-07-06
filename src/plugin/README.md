# plugin — 插件子系统框架（SDK 头 + 框架宿主）

本目录收敛插件子系统框架代码：SDK 公共头与框架宿主。Worker 侧插件管理
（注册/路由/元数据/运行时抽象/ZIP 解压）在 `src/worker/plugin_manager/`，编入 `dcp_worker_core`。
ZIP 解析机制（model_info.json 解析 / SHA256 / catalog / GenericDylibPlugin）不在本目录，
由 `plugins/model_loader/`（`libdcp_model_loader.so`）独占。

## 结构

```
src/plugin/
├── IPlugin.h             # SDK 头：IPlugin 接口 + PluginManifest struct + CalcFuncSignature（单一事实源）
├── PluginConstants.h     # SDK 头：协议版本 + 错误码 + 安装路径常量
├── PluginMeta.h          # 内部共享 DTO（PluginMeta，不对外安装）
├── CMakeLists.txt        # 定义 dcp::plugin_sdk + 挂载 host 子目录
└── host/                 # dcp_plugin_host 可执行文件（框架宿主）
    ├── PluginHostMain.cpp          # 入口：双模式加载 + 通用注册
    ├── PluginHostService.h/cpp     # brpc PluginRuntimeService 实现
    ├── PluginManifestLoader.h/cpp  # plugin.yaml 解析（LoadPluginManifest，host 内部）
    └── HostMainHelper.h/cpp        # 端口绑定 / server 启动
```

## 依赖链

```
dcp_plugin_host（框架宿主 exe）── dcp_common
dcp_worker_core（含 src/worker/plugin_manager/：PluginRegistry/PluginRegService/PluginMetaStore/PluginRuntime/PluginZipExtractor）→ dcp_worker / dcp_standalone
（ZIP 解析 model_info/model_id/catalog 在 plugins/model_loader/，不在此）
```

> 不再有 `dcp_plugin_common` 公共工具库：原三块各归其位——
> `plugin.yaml` 解析进 `host/PluginManifestLoader`，ZIP 解压进 `worker/plugin_manager/PluginZipExtractor`，
> Handshake RPC 内联进 `worker/plugin_manager/PluginRegService`。

## dcp::plugin_sdk（header-only INTERFACE 库）

SDK 头供外部插件作者与内部模块共用，由 `CMakeLists.txt` 定义为 `dcp::plugin_sdk`。
`IPlugin.h` / `PluginConstants.h` 通过 `install(FILES ...)` 安装为公共 SDK；
`PluginMeta.h` 为内部共享类型，不对外安装。`PluginManifest` struct 已并入 `IPlugin.h`，不再单独成文。

源码树内 `#include "plugin/xxx.h"` 经 include 路径 `src/`（由 `dcp_common` PUBLIC 提供）解析到本目录。

## 文件清单（SDK 头）

| 文件 | 职责 |
|------|------|
| `IPlugin.h` | 插件接口定义（`IPlugin` + `PluginManifest` struct + `CalcFuncSignature`，经 `DCPCreatePlugin/DCPDestroyPlugin` 暴露） |
| `PluginConstants.h` | 插件子系统共享常量（协议版本 + 错误码 + 安装路径） |
| `PluginMeta.h` | ZIP 插件元数据条目 `PluginMeta`（共享 DTO，供 `JobExecutor` 接口与 `PluginMetaStore` 共用） |

## 相关模块

| 模块 | 路径 | 说明 |
|------|------|------|
| 框架宿主 | `src/plugin/host/` | `dcp_plugin_host` 可执行文件（dlopen 插件 .so + 通用注册 + plugin.yaml 解析） |
| Worker 侧管理 | `src/worker/plugin_manager/` | 编入 `dcp_worker_core`（PluginRegistry/PluginRegService/PluginMetaStore/PluginRuntime/PluginZipExtractor） |
| ZIP 插件 | `plugins/model_loader/` | `libdcp_model_loader.so`（ZIP 机制独占：GenericDylibPlugin + model_info/model_id/catalog） |
| Proto 定义 | `src/common/proto/` | `plugin_runtime.proto`、`plugin_registry.proto` |

Master 不依赖 `dcp_plugin_host`/`dcp_worker_core`（Master 不直接管理插件）。
