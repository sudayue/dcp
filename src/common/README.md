# src/common — 公共模块

跨 Master / Worker / 插件协议共享的代码与生成物，输出静态库 **`dcp_common`**。

## 职责

- **Proto**：`proto/scheduler.proto`、`proto/plugin_runtime.proto` 等，由 `protoc` 统一生成 `.pb.cc/.pb.h`
- **配置**：`config/` 下 `AppConfig` 配置结构体 + `ConfigLoader` YAML 加载
- **执行器**：`executor/` 下 `JobExecutor` 抽象接口 + `RemoteJobExecutor`
- **工具**：`utils/log.h`、`utils/uuid.h`

> 插件 SDK 头与运行时实现已统一收敛至 `src/plugin/`（见 [src/plugin/README.md](../plugin/README.md)）。`dcp_common` 仅通过 include 路径传递 `#include "plugin/xxx.h"` 的解析（指向 `src/plugin/`）。

## 关键源文件

| 路径 | 职责 |
|------|------|
| `proto/scheduler.proto` | `dcp.v1` 作业、Worker 注册、`WorkerService` |
| `proto/plugin_runtime.proto` | `dcp.plugin.v1` Worker 与插件进程之间的 RPC |
| `job/JobModel.h` | `JobState`、`ErrorCode` 等公共模型定义 |
| `config/AppConfig.h` | YAML 配置结构体（Master / Worker / Standalone / Logging） |
| `config/ConfigLoader.h/cpp` | YAML 配置加载器 |
| `executor/JobExecutor.h` | 作业执行器抽象接口 |
| `executor/RemoteJobExecutor.h/cpp` | 分布式模式执行器，通过 brpc 调用 Worker |
| `utils/log.h`、`utils/uuid.h` | 日志宏 / UUID 生成 |

更完整的模块对照见 [docs/source-modules.md](../../docs/source-modules.md)。

## CMake

- 目标：`dcp_common`（`STATIC`）
- 依赖通过根 [`cmake/DcpDependencies.cmake`](../../cmake/DcpDependencies.cmake) 解析的 `protobuf`、`dcp::brpc`、`dcp::yaml_cpp` 等。

## 文档

- 源码模块总览：[docs/source-modules.md](../../docs/source-modules.md)
- 架构总览：[docs/architecture.md](../../docs/architecture.md)
- 开发者指南：[docs/developer-guide.md](../../docs/developer-guide.md)
