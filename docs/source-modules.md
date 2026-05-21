# 源码模块说明（src，不含 algorithm）

本文档面向**从源码定位职责**：`src/master`、`src/worker`、`src/common` 与 Proto 的对应关系及调用链。系统级架构见 [architecture.md](architecture.md)；插件模型见 [plugin-architecture.md](plugin-architecture.md)。

**范围**：不包含 [`src/algorithm/`](../src/algorithm) 下的外部算法树；算法以**独立插件进程**形式接入，见 `plugins/` 与上述插件文档。

## 模块划分与依赖方向

| 目录 | 静态库 / 可执行文件 | 职责摘要 |
|------|----------------------|----------|
| `src/common` | `dcp_common` | 共享模型、Proto 生成代码依赖、插件 manifest/进程、`WorkerSchedulerApi` 接口、日志宏等 |
| `src/master` | `dcp_master_core` + `dcp_master` | HTTP 北向 API、`JobRuntime` 作业与 Worker 列表、向 Worker 下发 `ExecuteJob` |
| `src/worker` | `dcp_worker_core` + `dcp_worker` | 加载插件、`PluginRuntimeManager`、对 Master 注册、实现 `WorkerService` |
| `src/standalone` | `dcp_standalone` | 单机模式入口，复用 `MasterServiceImpl` + `LocalJobExecutor`，链接 `dcp_algorithm_registrations` |

依赖关系：`master` / `worker` 均链接 `common`；**不**在 `src` 内直接链接 `src/algorithm`。

## Proto 与调用关系

- **`src/common/proto/scheduler.proto`**（`package dcp.v1`）：Master 与 Worker 共用的作业、清理、Worker 注册、算法列表、`ExecuteJob` 等消息；`WorkerService` 服务定义在此。
- **`src/master/proto/MasterHttp.proto`**（`package dcp.v1`，import scheduler）：`MasterHttpService` — 北向 HTTP + 南向与 Worker 相关的 RPC（如注册），与 brpc RESTful 路由配合。
- **`src/common/proto/plugin_runtime.proto`**（`package dcp.plugin.v1`）：Worker 进程与**插件进程**之间的 Handshake / Execute / HealthCheck。

## 关键文件与类（调用链中的位置）

| 组件 | 路径 | 在链中的角色 |
|------|------|----------------|
| `MasterApp` | `master/MasterApp.{h,cpp}` | Master 进程装配：注册 `MasterServiceImpl`、REST 路由、启动 `brpc::Server` |
| `MasterServiceImpl` | `master/service/MasterServiceImpl.{h,cpp}` | 统一入口：HTTP 与 RPC 转调 `JobRuntime`、维护到 Worker 的 Channel、触发清理等 |
| `JobRuntime` | `master/runtime/JobRuntime.{h,cpp}` | 作业内存状态、Worker 注册表、`workers.list` 命名服务、挑选 Worker 执行 |
| `WorkerApp` | `worker/WorkerApp.{h,cpp}` | Worker 装配：加载插件目录、注册 Master、启动 `WorkerServiceImpl` |
| `WorkerSchedulerClient` | `worker/runtime/WorkerSchedulerClient.{h,cpp}` | 实现 `WorkerSchedulerApi`：向 Master 的 `MasterHttpService` 发注册/注销等 RPC |
| `WorkerServiceImpl` | `worker/service/WorkerServiceImpl.{h,cpp}` | 接收 Master 的 `ExecuteJob`，转 `PluginRuntime::Execute` |
| `WorkerSchedulerApi` | `common/service/WorkerSchedulerApi.h` | Worker 侧访问 Master 的抽象接口（便于测试替换） |
| `PluginServiceBase` | `common/plugin/PluginServiceBase.{h,cpp}` | **插件服务基类**：内置 Handshake/HealthCheck，子类仅实现 Execute() |
| `PluginMainHelper` | `common/plugin/PluginMainHelper.{h,cpp}` | **插件进程入口辅助**：`RunPluginMain<T>()` 模板封装 gflags 解析→manifest 加载→brpc 注册→动态端口→通知父进程全流程 |
| `PluginRuntime` / `PluginRuntimeManager` | `common/plugin/PluginRuntime.{h,cpp}`、`PluginRuntimeManager.{h,cpp}` | 插件进程生命周期、按 algorithm 路由 Execute、重试与健康恢复 |
| `PluginRuntimeInProcess` | `common/plugin/PluginRuntimeInProcess.{h,cpp}` | 进程内插件运行时，通过 AlgorithmRegistry 查找并执行算法（供单机模式使用） |
| `PluginManifest` / `PluginProcessLauncher` | `common/plugin/PluginManifest.{h,cpp}`、`PluginProcessLauncher.{h,cpp}` | 解析 `plugin.yaml`；`posix_spawn`/`WaitForStartupMessage` 拉起插件 |
| `JobModel` | `common/model/JobModel.{h,cpp}` | `JobStatus`、`ErrorCode` 等与 Master/Worker 一致的错误与状态语义 |
| `ResultCleanup` | `common/cleanup/ResultCleanup.{h,cpp}` | Master 侧维护接口相关的结果目录清理策略（与实现中的文件模式匹配） |
| `log.h` | `common/utils/log.h` | 基于 butil 的 `INFOLOG`/`ERRLOG` 等宏 |

## 调用链示意（mermaid）

```mermaid
flowchart LR
  Client[HTTP_Client]
  MasterHttp[MasterServiceImpl]
  JR[JobRuntime]
  WS[WorkerServiceImpl]
  PR[PluginRuntimeManager]
  Plugin[PluginProcess]

  Client -->|HTTP| MasterHttp
  MasterHttp --> JR
  MasterHttp -->|brpc_ExecuteJob| WS
  WS --> PR
  PR -->|brpc| Plugin
```

说明：Master 侧通过 brpc Channel 调用 Worker 上注册的 `WorkerService::ExecuteJob`；Worker 侧再调用插件进程的 `PluginRuntimeService`。

## 目录索引

- [src/README.md](../src/README.md)：`src` 下子目录索引
- [src/master/README.md](../src/master/README.md)、[src/worker/README.md](../src/worker/README.md)、[src/common/README.md](../src/common/README.md)：各子模块说明

## 相关文档

- [architecture.md](architecture.md) — 总体架构与插件协议字段列表
- [plugin-architecture.md](plugin-architecture.md) — 插件包布局与 Worker 接入步骤
- [developer-guide.md](developer-guide.md) — 开发者流程
