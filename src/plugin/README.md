# plugin — 插件子系统框架（SDK 头 + 公共工具 + 框架宿主 + Worker 侧管理）

本目录收敛插件子系统框架代码：SDK 公共头、公共工具库、框架宿主、Worker 侧插件管理库。
ZIP 机制（model_info.json 解析 / SHA256 / catalog / GenericDylibPlugin）不在本目录，
由 `plugins/model_manager/`（`libdcp_model_manager.so`）独占。

## 结构

```
src/plugin/
├── IPlugin.h / PluginManifest.h / PluginConstants.h / PluginMeta.h  # SDK 头（单一事实源）
├── CMakeLists.txt        # 定义 dcp::plugin_sdk + 挂载 common/host/worker_runtime 子目录
├── common/               # dcp_plugin_common 静态库（host/worker 共用工具）
│   ├── PluginUtils.h/cpp       # ZIP 解压（仅解压，不解析 model_info.json）
│   ├── PluginManifest.cpp      # LoadPluginManifest 解析（plugin.yaml）
│   └── PluginMainHelper.h/cpp  # DoHandshakeRpc 握手协议
├── host/                 # dcp_plugin_host 可执行文件（框架宿主）
│   ├── PluginHostMain.cpp      # 入口：两阶段加载 + 通用注册
│   ├── PluginHostService.h/cpp # brpc PluginRuntimeService 实现
│   └── HostMainHelper.h/cpp    # 端口绑定 / server 启动
└── worker_runtime/       # dcp_plugin_worker_runtime 静态库（Worker 侧插件管理）
    ├── PluginRuntime.h         # 抽象接口（header-only）
    ├── PluginMetaStore.h/cpp   # 元数据存储（运行时自注册填充）
    ├── PluginRegService.h/cpp  # RegisterModel RPC 接收
    └── ModelRegistry.h/cpp     # model_id → port 路由表
```

## 依赖链

```
dcp_plugin_common ── dcp_plugin_host（框架宿主 exe）
├── dcp_plugin_worker_runtime → dcp_worker_core → dcp_worker / dcp_standalone
└── （ZIP 工具 model_info/model_id/catalog 在 plugins/model_manager/，不在此）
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
| `PluginManifest.h` | 插件清单数据结构（与 `plugin.yaml` 字段对应，纯 struct） |
| `PluginConstants.h` | 插件子系统共享常量（协议版本 + 错误码 + 安装路径） |
| `PluginMeta.h` | ZIP 插件元数据条目 `PluginMeta`（共享 DTO，供 `JobExecutor` 接口与 `PluginMetaStore` 共用） |

## 相关模块

| 模块 | 路径 | 说明 |
|------|------|------|
| 公共工具库 | `src/plugin/common/` | `dcp_plugin_common` 静态库（host/worker 共用） |
| 框架宿主 | `src/plugin/host/` | `dcp_plugin_host` 可执行文件（dlopen 插件 .so + 通用注册） |
| Worker 侧管理库 | `src/plugin/worker_runtime/` | `dcp_plugin_worker_runtime` 静态库（仅 worker 链接） |
| ZIP 插件 | `plugins/model_manager/` | `libdcp_model_manager.so`（ZIP 机制独占：GenericDylibPlugin + model_info/model_id/catalog） |
| Proto 定义 | `src/common/proto/` | `plugin_runtime.proto`、`plugin_registry.proto` |

Master 不依赖 `dcp_plugin_common`/`dcp_plugin_host`/`dcp_plugin_worker_runtime`（Master 不直接管理插件）。
