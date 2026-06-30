# plugin — 插件 SDK 公共头（dcp::plugin_sdk 单一事实源）

本目录仅存放插件 SDK 的公共头文件，供 `dcp::plugin_sdk`（header-only INTERFACE 库）
安装给外部插件作者，并供 master/worker/standalone 共用。**不含任何 .cpp 实现**。

> 插件运行时实现（manifest 解析、ZIP 解压、元数据存储、进程入口辅助等）已迁移至
> `src/plugin_runtime/`；通用插件宿主进程位于 `src/plugin_host/`；generic wrapper .so
> 位于 `src/plugin_runtime/generic/`。Master 不依赖 `dcp_plugin_runtime`。

## 文件清单

| 文件 | 职责 |
|------|------|
| `IPlugin.h` | 插件接口定义（Model B 插件实现此接口，经 `DCPCreatePlugin/DCPDestroyPlugin` 暴露） |
| `PluginManifest.h` | 插件清单数据结构（与 `plugin.yaml` 字段一一对应，纯 struct + nlohmann_json） |
| `PluginConstants.h` | 插件子系统共享常量（协议版本 + 错误码 + 安装路径） |
| `PluginMeta.h` | ZIP 插件元数据条目 `PluginMeta`（共享 DTO，供 `JobExecutor` 接口与 `PluginMetaStore` 共用） |

前三个头由 `sdk/dcp_plugin_sdk/CMakeLists.txt` 的 `install(FILES ...)` 安装为公共 SDK。
`PluginMeta.h` 为内部共享类型，不对外安装。

## 相关模块

| 模块 | 路径 | 说明 |
|------|------|------|
| 插件运行时库 | `src/plugin_runtime/` | `dcp_plugin_runtime` 静态库（worker/standalone/PluginHost 共用） |
| 通用 wrapper .so | `src/plugin_runtime/generic/` | `dcp_generic_plugin` 共享库 |
| 插件宿主进程 | `src/plugin_host/` | `dcp_plugin_host` 可执行文件 |
| Proto 定义 | `src/common/proto/` | `plugin_runtime.proto`、`plugin_registry.proto` |

详见 [docs/architecture.md](../../../docs/architecture.md)。
