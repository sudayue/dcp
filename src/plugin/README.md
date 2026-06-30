# plugin — 插件子系统子树（SDK 头 + 运行时 + 宿主进程）

本目录收敛插件子系统全部源码：SDK 公共头、运行时实现库、通用宿主进程。

## 结构

```
src/plugin/
├── IPlugin.h / PluginManifest.h / PluginConstants.h / PluginMeta.h  # SDK 头（单一事实源）
├── CMakeLists.txt        # 定义 dcp::plugin_sdk + 挂载 runtime/host 子目录
├── runtime/              # dcp_plugin_runtime 静态库（manifest 解析、ZIP 解压、元数据存储、进程入口辅助、benchmark catalog）
│   └── generic/          # dcp_generic_plugin 通用 wrapper .so
└── host/                 # dcp_plugin_host 通用插件宿主进程
```

## dcp::plugin_sdk（header-only INTERFACE 库）

SDK 头供外部插件作者与内部模块共用，由 `CMakeLists.txt` 定义为 `dcp::plugin_sdk`。
`IPlugin.h` / `PluginManifest.h` / `PluginConstants.h` 通过 `install(FILES ...)` 安装为公共 SDK；
`PluginMeta.h` 为内部共享类型，不对外安装。

源码树内 `#include "plugin/xxx.h"` 经 include 路径 `src/` 解析到本目录。

## 文件清单（SDK 头）

| 文件 | 职责 |
|------|------|
| `IPlugin.h` | 插件接口定义（Model B 插件实现此接口，经 `DCPCreatePlugin/DCPDestroyPlugin` 暴露） |
| `PluginManifest.h` | 插件清单数据结构（与 `plugin.yaml` 字段一一对应，纯 struct + nlohmann_json） |
| `PluginConstants.h` | 插件子系统共享常量（协议版本 + 错误码 + 安装路径） |
| `PluginMeta.h` | ZIP 插件元数据条目 `PluginMeta`（共享 DTO，供 `JobExecutor` 接口与 `PluginMetaStore` 共用） |

## 相关模块

| 模块 | 路径 | 说明 |
|------|------|------|
| 插件运行时库 | `src/plugin/runtime/` | `dcp_plugin_runtime` 静态库（worker/standalone/PluginHost 共用） |
| 通用 wrapper .so | `src/plugin/runtime/generic/` | `dcp_generic_plugin` 共享库 |
| 插件宿主进程 | `src/plugin/host/` | `dcp_plugin_host` 可执行文件 |
| Proto 定义 | `src/common/proto/` | `plugin_runtime.proto`、`plugin_registry.proto` |

Master 不依赖 `dcp_plugin_runtime`（Master 不直接管理插件）。

详见 [docs/architecture.md](../../docs/architecture.md)。
