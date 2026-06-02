# 源码模块说明

本文档面向**从源码定位职责**：`src/master`、`src/worker`、`src/common` 与 Proto 的对应关系及调用链。系统级架构见 [architecture.md](architecture.md)。

**范围**：不包含 `src/algorithm/` 下的外部算法树；算法以**独立插件进程**形式接入，见 `plugins/` 与架构文档。

## 模块划分与依赖方向

| 目录 | 静态库 / 可执行文件 | 职责摘要 |
|------|----------------------|----------|
| `src/common` | `dcp_common` | 共享模型、Proto 生成代码、插件 manifest/进程、执行器、算法注册表、日志宏 |
| `src/master` | `dcp_master_core` + `dcp_master` | HTTP 北向 API、`JobRuntime` 作业状态、`WorkerRegistry` Worker 管理、向 Worker 下发 `ExecuteJob` |
| `src/worker` | `dcp_worker_core` + `dcp_worker` | 加载插件、`PluginRuntimeManager`、对 Master 注册、实现 `WorkerService` |
| `src/standalone` | `dcp_standalone` | 单机模式入口，复用 `MasterServiceImpl` + `LocalJobExecutor` |

依赖关系：`master` / `worker` 均链接 `common`；Worker 不直接链接算法实现。

## Proto 与调用关系

| Proto 文件 | Package | 用途 |
|---|---|---|
| `src/common/proto/scheduler.proto` | `dcp.v1` | Master/Worker 共用消息、WorkerService 定义 |
| `src/common/proto/MasterHttp.proto` | `dcp.v1` | MasterHttpService（北向 HTTP + 南向 RPC） |
| `src/common/proto/plugin_runtime.proto` | `dcp.plugin.v1` | Worker ↔ Plugin Process 协议 |

## 关键类与文件

| 类 | 路径 | 职责 |
|----|------|------|
| `MasterApp` | `master/MasterApp.h` | Master 进程装配：注册 `MasterServiceImpl`、REST 路由、启动 `brpc::Server` |
| `MasterServiceImpl` | `master/service/MasterServiceImpl.h` | 统一入口：HTTP 与 RPC 转调 `JobDispatcher`，维护到 Worker 的 Channel |
| `JobRuntime` | `master/runtime/JobRuntime.h` | 作业内存状态管理 |
| `JobDispatcher` | `master/service/JobDispatcher.h` | 作业分发调度，通过 Executor 抽象执行 |
| `WorkerRegistry` | `master/service/WorkerRegistry.h` | 基于文件的 Worker 注册表，维护 `workers.list`，算法映射在内存中维护 |
| `DispatchChannelManager` | `master/service/DispatchChannelManager.h` | 管理到 Worker 的 brpc Channel，基于 `workers.list` 命名服务 |
| `RpcJobExecutor` | `common/executor/RpcJobExecutor.h` | 分布式模式执行器，通过 brpc 调用 Worker |
| `LocalJobExecutor` | `common/executor/LocalJobExecutor.h` | 单机模式执行器，通过 `AlgorithmRegistry` 执行 |
| `WorkerApp` | `worker/WorkerApp.h` | Worker 装配：加载插件目录、注册 Master、启动 `WorkerServiceImpl` |
| `WorkerSchedulerClient` | `worker/runtime/WorkerSchedulerClient.h` | 向 Master 发起注册/注销 RPC |
| `WorkerServiceImpl` | `worker/service/WorkerServiceImpl.h` | 接收 Master 的 `ExecuteJob`，转发给 `PluginRuntimeManager` |
| `PluginServiceBase` | `common/plugin/PluginServiceBase.h` | **插件服务基类**：内置 Handshake/HealthCheck，子类仅实现 Execute() |
| `PluginMainHelper` | `common/plugin/PluginMainHelper.h` | **插件入口辅助**：`RunPluginMain<T>()` 封装 manifest 加载→brpc 注册→动态端口→通知父进程 |
| `PluginRuntimeManager` | `common/plugin/PluginRuntimeManager.h` | 插件进程生命周期、按 algorithm 路由 Execute、重试与健康恢复 |
| `PluginManifest` | `common/plugin/PluginManifest.h` | 解析 `plugin.yaml` |
| `PluginProcessLauncher` | `common/plugin/PluginProcessLauncher.h` | `posix_spawn` 拉起插件进程 |
| `AlgorithmRegistry` | `common/algorithm/AlgorithmRegistry.h` | Standalone 模式静态算法注册表 |
| `JobModel` | `common/JobModel.h` | `JobStatus`、`ErrorCode` 等公共模型定义 |
| `AppConfig` | `common/config/AppConfig.h` | YAML 配置结构体（Master / Worker / Standalone / Logging） |
| `PluginConstants` | `common/plugin/PluginConstants.h` | 插件协议版本、错误码、安装路径常量 |

## 调用链

```mermaid
flowchart LR
  Client[HTTP_Client]
  MasterHttp[MasterServiceImpl]
  JD[JobDispatcher]
  WS[WorkerServiceImpl]
  PR[PluginRuntimeManager]
  Plugin[PluginProcess]

  Client -->|HTTP| MasterHttp
  MasterHttp --> JD
  MasterHttp -->|brpc ExecuteJob| WS
  WS --> PR
  PR -->|brpc| Plugin
```

Master 侧通过 brpc Channel 调用 Worker 上注册的 `WorkerService::ExecuteJob`；Worker 侧再调用插件进程的 `PluginRuntimeService`。

## 相关文档

- [architecture.md](architecture.md) — 总体架构与插件协议
- [developer-guide.md](developer-guide.md) — 开发者流程
- [config-reference.md](config-reference.md) — YAML 配置参考
