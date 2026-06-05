# src/common — 公共模块

跨 Master / Worker / 插件协议共享的代码与生成物，输出静态库 **`dcp_common`**。

## 职责

- **Proto**：`proto/scheduler.proto`、`proto/plugin_runtime.proto` 等，由 `protoc` 统一生成 `.pb.cc/.pb.h`
- **配置**：`config/` 下 `AppConfig` 配置结构体 + `ConfigLoader` YAML 加载
- **执行器**：`executor/` 下 `JobExecutor` 抽象接口 + `LocalJobExecutor` / `RpcJobExecutor`
- **插件运行时**：`plugin/` 下 manifest 解析、`PluginRuntime` 抽象接口、`PluginRuntimeDylib` dlopen 加载、`PluginMainHelper` 入口辅助、`PluginHostService` 进程外宿主、`GenericDylibPlugin` 通用 wrapper、`PluginWatcher` 热加载监控、`PluginMetaStore` 元数据存储、`PluginUtils` 解压工具
- **算法注册**：`algorithm/AlgorithmRegistry` 静态注册（Standalone 回退路径）
- **工具**：`utils/log.h`、`utils/uuid.h`

## 关键源文件

| 路径 | 职责 |
|------|------|
| `proto/scheduler.proto` | `dcp.v1` 作业、Worker 注册、`WorkerService` |
| `proto/plugin_runtime.proto` | `dcp.plugin.v1` Worker 与插件进程之间的 RPC |
| `JobModel.h` | `JobStatus`、`ErrorCode` 等公共模型定义 |
| `config/AppConfig.h` | YAML 配置结构体（Master / Worker / Standalone / Logging） |
| `config/ConfigLoader.h/cpp` | YAML 配置加载器 |
| `executor/JobExecutor.h` | 作业执行器抽象接口 |
| `executor/LocalJobExecutor.h/cpp` | 单机模式执行器，委托 `PluginRuntime` |
| `executor/RpcJobExecutor.h/cpp` | 分布式模式执行器，通过 brpc 调用 Worker |
| `algorithm/AlgorithmRegistry.h/cpp` | Standalone 模式静态算法注册表 |
| `plugin/PluginManifest.h/cpp` | `plugin.yaml` 解析、校验、算法规范化 |
| `plugin/PluginConstants.h` | 协议版本、错误码常量 |
| `plugin/PluginRuntime.h` | 插件运行时抽象接口 |
| `plugin/runtime/PluginRuntimeDylib.h/cpp` | dlopen 进程内运行时，调用 `IPlugin`（回退 `AlgorithmRegistry`） |
| `plugin/host/PluginHostService.h/cpp` | Model B 出进程宿主，桥接 brpc RPC → `IPlugin` |
| `plugin/host/PluginHostMain.cpp` | PluginHost 进程入口 |
| `plugin/PluginMainHelper.h/cpp` | 插件入口辅助：`RunPluginMain<T>()` |
| `plugin/IPlugin.h` | 插件接口定义 |
| `plugin/GenericDylibPlugin.h/cpp` | Model B 通用 wrapper，通过 `model_info.json` 零代码适配预编译 .so |
| `plugin/PluginMetaStore.h/cpp` | ZIP 插件元数据存储 |
| `plugin/PluginWatcher.h/cpp` | inotify 插件目录热加载监控 |
| `plugin/PluginUtils.h/cpp` | ZIP 解压、plugin.yaml 自动生成、model_id 计算 |
| `utils/log.h`、`utils/uuid.h` | 日志宏 / UUID 生成 |

更完整的模块对照见 [docs/source-modules.md](../../docs/source-modules.md)。

## CMake

- 目标：`dcp_common`（`STATIC`）
- 依赖通过根 [`cmake/DcpDependencies.cmake`](../../cmake/DcpDependencies.cmake) 解析的 `protobuf`、`dcp::brpc`、`dcp::yaml_cpp` 等。

## 文档

- 源码模块总览：[docs/source-modules.md](../../docs/source-modules.md)
- 架构总览：[docs/architecture.md](../../docs/architecture.md)
- 开发者指南：[docs/developer-guide.md](../../docs/developer-guide.md)
