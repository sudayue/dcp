# src/common — 公共模块

跨 Master / Worker / 插件协议共享的代码与生成物，按职责输出协议、配置、运行时支持与日志静态库。

## 职责

- **Proto**：`Proto/scheduler.proto`、`Proto/plugin_runtime.proto` 等，由 `protoc` 统一生成 `.pb.cc/.pb.h`
- **配置**：`Config/` 下 `AppConfig` 配置结构体 + `ConfigLoader` YAML 加载
- **运行时支持**：安全签名、运行时默认值和共享插件类型
- **日志**：`Log/` 下日志宏与初始化配置
- **工具**：`Uuid/Uuid.h` UUID 生成

> 插件 SDK 头位于 `src/plugins/`（见 [src/plugins/README.md](../plugins/README.md)），由独立的
> `dcp::plugin_sdk` 目标提供，不再通过 common 目标传递 include 路径。

> **决策记录（2026-07）：本项目无 Observability（指标 / 监控）业务需求。**
> 原 `Observability/PluginMetrics.*`（bvar 指标）已删除。请勿重新引入本目录或任何同类
> 指标模块（bvar / Prometheus 等）。如未来确有需求，须先经架构评审再恢复。

## 关键源文件

| 路径 | 职责 |
|------|------|
| `Proto/scheduler.proto` | `dcp.v1` 作业、Worker 注册、`WorkerService` |
| `Proto/plugin_runtime.proto` | `dcp.plugin.v1` Worker 与插件进程之间的 RPC |
| `Job/JobModel.h` | `JobState`、`ErrorCode` 等公共模型定义 |
| `Config/AppConfig.h` | YAML 配置结构体（Master / Worker / Standalone / Logging） |
| `Config/ConfigLoader.h/cpp` | YAML 配置加载器 |
| `Plugin/PluginKind.h` | Host/Model 插件类型及协议字符串解析 |
| `Security/PluginRequestAuth.h/cpp` | 插件与 Worker 控制面 HMAC 签名 |
| `Runtime/RuntimeDefaults.h` | 跨进程运行时默认值 |
| `Log/Log.h`、`Uuid/Uuid.h` | 日志宏 / UUID 生成 |

更完整的模块对照见 [docs/source-modules.md](../../docs/source-modules.md)。

## CMake

- `dcp::protocol`：四组共享 proto，只公开 protobuf。
- `dcp::config`：配置结构与 YAML 加载，公开 `dcp::log`，私有依赖 yaml-cpp。
- `dcp::runtime_support`：共享运行时接口与安全签名，公开协议，私有依赖 OpenSSL。
- `dcp::log`：日志宏、配置与初始化，公开 spdlog。

## 文档

- 源码模块总览：[docs/source-modules.md](../../docs/source-modules.md)
- 架构总览：[docs/architecture.md](../../docs/architecture.md)
- 开发者指南：[docs/developer-guide.md](../../docs/developer-guide.md)
