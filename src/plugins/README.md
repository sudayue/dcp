# plugin — 插件子系统框架（SDK 头 + 框架宿主）

本目录收敛插件子系统框架代码：SDK 公共头与框架宿主。Worker 侧插件管理
（注册/路由/元数据/运行时抽象/ZIP 解压）在 `src/worker/plugin_manager/`，编入 `dcp_worker_core`。
ZIP 解析机制（model_info.json 解析 / SHA256 / catalog / dlopen）不在本目录，
由 `src/plugins/ModelManager/`（`dcp_model_manager`）独占。

## 结构

```
src/plugins/
├── IPlugin.h             # SDK 头：IPlugin 接口 + PluginManifest struct + CalcFuncSignature（单一事实源）
├── PluginConstants.h     # SDK 头：协议版本 + 错误码 + 安装路径常量
├── PluginMeta.h          # 内部共享 DTO（PluginMeta，不对外安装）
├── CMakeLists.txt        # 定义 dcp::plugin_sdk + 挂载 host 子目录
├── Host/                 # dcp_plugin_host 可执行文件（框架宿主）
│   ├── PluginHostMain.cpp          # 入口：双模式加载 + 通用注册
│   ├── PluginHostService.h/cpp     # brpc PluginRuntimeService 实现
│   ├── PluginManifestLoader.h/cpp  # plugin.yaml 解析（LoadPluginManifest，host 内部）
│   └── HostMainHelper.h/cpp        # 端口绑定 / server 启动
└── ModelManager/         # dcp_model_manager 可执行文件（ZIP 算法包宿主）
    ├── ModelManagerMain.cpp
    ├── ModelManagerService.h/cpp
    ├── Loader/
    │   ├── ModelLoader.h/cpp       # ZIP 算法包加载器（dlopen + dlsym + ELF 预检）
    │   └── ModelInfoJson.h/cpp     # model_info.json 解析
    └── RegistrationHelper.h/cpp    # RegisterModel RPC 辅助
```

## 依赖链

```
dcp_plugin_host（框架宿主 exe）── dcp::config + dcp::protocol + dcp::runtime_support
dcp_worker_core（含 src/worker/plugin_manager/：PluginRegistry/PluginRegService/PluginMetaStore/PluginRuntime/PluginZipExtractor）→ dcp_worker / dcp_standalone
dcp_model_manager（ZIP 算法包宿主 exe）── dcp::protocol + dcp::runtime_support（ZIP 解析 model_info/model_id/catalog 在 src/plugins/ModelManager/Loader/，不在此）
```

> 不再有 `dcp_plugin_common` 公共工具库：原三块各归其位——
> `plugin.yaml` 解析进 `host/PluginManifestLoader`，ZIP 解压进 `worker/plugin_manager/PluginZipExtractor`，
> Handshake RPC 内联进 `worker/plugin_manager/PluginRegService`。

## dcp::plugin_sdk（header-only INTERFACE 库）

SDK 头供外部插件作者与内部模块共用，由 `CMakeLists.txt` 定义为 `dcp::plugin_sdk`。
`IPlugin.h` / `PluginConstants.h` 通过 `install(FILES ...)` 安装为公共 SDK；
`PluginMeta.h` 为内部共享类型，不对外安装。`PluginManifest` struct 已并入 `IPlugin.h`，不再单独成文。

源码树内 `#include "plugins/xxx.h"` 经 `dcp::plugin_sdk` 提供的 `src/` include 路径解析到本目录。

## 文件清单（SDK 头）

| 文件 | 职责 |
|------|------|
| `IPlugin.h` | 插件接口定义（`IPlugin` + `PluginManifest` struct + `CalcFuncSignature`，经 `DCPCreatePlugin/DCPDestroyPlugin` 暴露） |
| `PluginConstants.h` | 插件子系统共享常量（协议版本 + 错误码 + 安装路径） |
| `PluginMeta.h` | ZIP 插件元数据条目 `PluginMeta`（共享 DTO，供 `JobExecutor` 接口与 `PluginMetaStore` 共用） |

## 相关模块

| 模块 | 路径 | 说明 |
|------|------|------|
| 框架宿主 | `src/plugins/Host/` | `dcp_plugin_host` 可执行文件（dlopen 插件 .so + 通用注册 + plugin.yaml 解析） |
| ZIP 算法包宿主 | `src/plugins/ModelManager/` | `dcp_model_manager` 可执行文件（直接 dlopen 预编译算法 .so，不经 IPlugin 桥接） |
| Worker 侧管理 | `src/worker/plugin_manager/` | 编入 `dcp_worker_core`（PluginRegistry/PluginRegService/PluginMetaStore/PluginRuntime/PluginZipExtractor） |
| Proto 定义 | `src/common/proto/` | `plugin_runtime.proto`、`plugin_registry.proto` |

Master 不依赖 `dcp_plugin_host`/`dcp_worker_core`（Master 不直接管理插件）。
