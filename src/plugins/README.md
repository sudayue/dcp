# plugin — 插件子系统框架（SDK 头 + 框架宿主）

本目录收敛插件子系统框架代码：SDK 公共头与框架宿主。Worker 侧插件管理
（注册/路由/元数据/任务协调）在 `src/worker/Plugin/`，编入 `dcp_worker_core`。
ZIP 解析机制（model_info.json 解析 / SHA256 / dlopen）不在本目录，
由 `src/plugins/Model/`（`dcp_model_host`）独占。

## 结构

```
src/plugins/
├── IPlugin.h             # SDK 头：IPlugin 接口 + PluginManifest struct + CalcFuncSignature（单一事实源）
├── PluginConstants.h     # SDK 头：协议版本 + 结果码 + 注册边界 + 超时常量
├── CMakeLists.txt        # 定义 dcp::plugin_sdk + 挂载 host 子目录
├── Host/                 # dcp_plugin_host 可执行文件（框架宿主）
│   ├── PluginHostConfig.h/cpp      # PluginHost YAML 字段映射与业务校验
│   ├── PluginHostMain.cpp          # 入口：加载插件 + 主动注册
│   ├── PluginHostService.h/cpp     # brpc PluginRuntimeService 实现
│   ├── PluginManifestLoader.h/cpp  # plugin.yaml 解析（LoadPluginManifest，host 内部）
└── Model/            # dcp_model_host 可执行文件（ZIP 算法包单模型宿主）
    ├── ModelHostMain.cpp
    ├── ModelHostService.h/cpp
    ├── Loader/
    │   ├── ModelLoader.h/cpp       # ZIP 算法包加载器（dlopen + dlsym + ELF 预检）
    ├── Registry/
    │   ├── ModelRegistry.h/cpp     # plugin_id 解析（只读查询 plugin.db + 字段规范化）
    └── RegistrationHelper.h/cpp    # RegisterPlugin/RenewLease RPC 辅助
```

## 依赖链

```
dcp_plugin_host（框架宿主 exe）── dcp::config + dcp::protocol
dcp_worker_core（含 PluginDirectory、PluginClient、PluginRegistrationService 和 TaskCoordinator）→ dcp_worker / dcp_standalone
dcp_model_host（ZIP 算法包宿主 exe）── dcp::protocol（ZIP 解析 model_info 在 src/plugins/Model/Package/ + Runtime/，plugin_id 解析在同目录 Registry/，不在此）
```

> 不再有 `dcp_plugin_common` 公共工具库：原三块各归其位——
> `plugin.yaml` 解析归 `Host/PluginManifestLoader`，ZIP 模型解析归 `Model/Loader`，Handshake RPC 归
> `worker/Plugin/Registration/PluginRegistrationService` 经 `PluginClient` 完成。

## dcp::plugin_sdk（header-only INTERFACE 库）

SDK 头供外部插件作者与内部模块共用，由 `CMakeLists.txt` 定义为 `dcp::plugin_sdk`。
`IPlugin.h` / `PluginConstants.h` 通过 `install(FILES ...)` 安装为公共 SDK；
`PluginManifest` struct 已并入 `IPlugin.h`，不再单独成文。

源码树内 `#include "plugins/xxx.h"` 经 `dcp::plugin_sdk` 提供的 `src/` include 路径解析到本目录。

## 文件清单（SDK 头）

| 文件 | 职责 |
|------|------|
| `IPlugin.h` | 插件接口定义（`IPlugin` + `PluginManifest` struct + `CalcFuncSignature`，经 `DCPCreatePlugin/DCPDestroyPlugin` 暴露） |
| `PluginConstants.h` | 插件子系统共享常量（协议版本 + SDK 结果码 + 注册字段边界 + 超时） |

## 相关模块

| 模块 | 路径 | 说明 |
|------|------|------|
| 框架宿主 | `src/plugins/Host/` | `dcp_plugin_host` 可执行文件（dlopen 插件 .so + 通用注册 + plugin.yaml 解析） |
| ZIP 算法包宿主 | `src/plugins/Model/` | `dcp_model_host` 可执行文件（直接 dlopen 预编译算法 .so，不经 IPlugin 桥接） |
| Worker 侧管理 | `src/worker/Plugin/` | 编入 `dcp_worker_core`（Directory/Client/Health/Store/Snapshot/Registration） |
| Proto 定义 | `src/common/Protocol/WorkerPlugin/` | `plugin_runtime.proto`、`plugin_registration.proto` |

Master 不依赖 `dcp_plugin_host`/`dcp_worker_core`（Master 不直接管理插件）。
