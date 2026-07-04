# plugin — 插件子系统框架（SDK 头 + 公共工具 + Worker 侧管理）

本目录收敛插件子系统框架代码：SDK 公共头、公共工具库、Worker 侧插件管理库。

模型管理插件（`dcp_model_manager`）和模型加载器（`dcp_model_loader`）已迁出到
`plugins/model_manager/`，作为业务插件独立维护。

## 结构

```
src/plugin/
├── IPlugin.h / PluginManifest.h / PluginConstants.h / PluginMeta.h  # SDK 头（单一事实源）
├── CMakeLists.txt        # 定义 dcp::plugin_sdk + 挂载 common/worker_runtime 子目录
├── common/               # dcp_plugin_common 静态库（host/worker 共用工具）
│   ├── PluginUtils.h/cpp       # ZIP 解压/扫描、ComputeModelId
│   ├── PluginManifest.cpp      # LoadPluginManifest 解析
│   ├── PluginMainHelper.h/cpp  # DoHandshakeRpc 握手协议
│   └── BenchmarkCatalog.h/cpp  # catalog JSON 解析
└── worker_runtime/       # dcp_plugin_worker_runtime 静态库（Worker 侧插件管理）
    ├── PluginRuntime.h         # 抽象接口（header-only）
    ├── PluginMetaStore.h/cpp   # 元数据存储
    ├── PluginRegService.h/cpp  # RegisterModel RPC 接收
    └── ModelRegistry.h/cpp     # model_id → port 路由表
```

## 依赖链

```
dcp_plugin_common
├── dcp_plugin_worker_runtime → dcp_worker_core → dcp_worker / dcp_standalone
└── plugins/model_manager/dcp_model_manager（业务插件，非框架）
```

## dcp::plugin_sdk（header-only INTERFACE 库）

SDK 头供外部插件作者与内部模块共用，由 `CMakeLists.txt` 定义为 `dcp::plugin_sdk`。
`IPlugin.h` / `PluginManifest.h` / `PluginConstants.h` 通过 `install(FILES ...)` 安装为公共 SDK；
`PluginMeta.h` 为内部共享类型，不对外安装。

源码树内 `#include "plugin/xxx.h"` 经 include 路径 `src/` 解析到本目录。

## 文件清单（SDK 头）

| 文件 | 职责 |
|------|------|
| `IPlugin.h` | 插件接口定义（插件实现此接口，经 `DCPCreatePlugin/DCPDestroyPlugin` 暴露） |
| `PluginManifest.h` | 插件清单数据结构（与 `plugin.yaml` 字段一一对应，纯 struct + nlohmann_json） |
| `PluginConstants.h` | 插件子系统共享常量（协议版本 + 错误码 + 安装路径） |
| `PluginMeta.h` | ZIP 插件元数据条目 `PluginMeta`（共享 DTO，供 `JobExecutor` 接口与 `PluginMetaStore` 共用） |

## 相关模块

| 模块 | 路径 | 说明 |
|------|------|------|
| 公共工具库 | `src/plugin/common/` | `dcp_plugin_common` 静态库（host/worker 共用） |
| Worker 侧管理库 | `src/plugin/worker_runtime/` | `dcp_plugin_worker_runtime` 静态库（仅 worker 链接） |
| 模型管理插件 | `plugins/model_manager/` | `dcp_model_manager` 可执行文件 + `dcp_model_loader` .so |
| Proto 定义 | `src/common/proto/` | `plugin_runtime.proto`、`plugin_registry.proto` |

Master 不依赖 `dcp_plugin_common`/`dcp_plugin_worker_runtime`（Master 不直接管理插件）。
