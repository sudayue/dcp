# 源码模块说明

本文档面向**从源码定位职责**：`src/master`、`src/worker`、`src/common` 与 Proto 的对应关系及调用链。系统级架构见 [architecture.md](architecture.md)。

**范围**：不包含 `plugins/` 下的外部算法源码；算法以**插件包**形式接入（独立进程或 .so 动态库），见 `plugins/` 与架构文档。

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
| `src/common/proto/plugin_runtime.proto` | `dcp.plugin.v1` | Worker ↔ Plugin Process 执行协议 |
| `src/common/proto/plugin_registry.proto` | `dcp.standalone.v1` | Plugin → Worker 注册协议（RegisterModel / UnregisterModel） |

## 关键类与文件

| 类 | 路径 | 职责 |
|----|------|------|
| `MasterApp` | `master/MasterApp.h` | Master 进程装配：注册 `MasterServiceImpl`、REST 路由、启动 `brpc::Server` |
| `MasterServiceImpl` | `master/service/MasterServiceImpl.h` | 统一入口：HTTP 与 RPC 转调 `JobDispatcher`，维护到 Worker 的 Channel |
| `JobRuntime` | `master/runtime/JobRuntime.h` | 作业内存状态管理 |
| `JobDispatcher` | `master/service/JobDispatcher.h` | 作业分发调度，通过 Executor 抽象执行 |
| `WorkerRegistry` | `master/service/WorkerRegistry.h` | 基于文件的 Worker 注册表，维护 `workers.list`，算法映射在内存中维护 |
| `DispatchChannelManager` | `master/service/DispatchChannelManager.h` | 管理到 Worker 的 brpc Channel，基于 `workers.list` 命名服务 |
| `MasterTypes` | `master/service/MasterTypes.h` | Master 共享类型：`RunMode` 枚举（kStandalone / kDistributed） |
| `Metrics` | `master/Metrics.h` | 核心业务指标（bvar）：作业提交/成功/失败计数、延迟、Worker 数目 |
| `StandaloneApp` | `standalone/StandaloneApp.h` | Standalone 进程装配：组合 `MasterServiceImpl` + `WorkerComponent` + `PluginRuntimeDylib` |
| `ModelRegistry` | `standalone/ModelRegistry.h` | Worker 侧模型路由表：model_id → port 映射，线程安全 |
| `PluginRegService` | `standalone/PluginRegService.h` | Worker 侧插件注册服务：接收插件容器的 `RegisterModel` RPC |
| `WorkerComponent` | `standalone/WorkerComponent.h` | 整合模型路由 + 插件注册 + 执行调度的 Worker 组件 |
| `WorkerComponentExecutor` | `standalone/WorkerComponentExecutor.h` | 基于 `WorkerComponent` 的 `JobExecutor` 实现 |
| `RpcJobExecutor` | `common/executor/RpcJobExecutor.h` | 分布式模式执行器，通过 brpc 调用 Worker |
| `LocalJobExecutor` | `common/executor/LocalJobExecutor.h` | 单机模式执行器，通过 `PluginRuntime` 执行 |
| `JobExecutor` | `common/executor/JobExecutor.h` | 作业执行器抽象接口，统一 RPC 与本地执行 |
| `PluginRuntime` | `common/plugin/PluginRuntime.h` | Worker 与插件运行时交互的抽象接口，定义 LoadPlugin / Execute / UnloadPlugin |
| `PluginRuntimeDylib` | `common/plugin/runtime/PluginRuntimeDylib.h` | `PluginRuntime` 的 dlopen 实现，进程内加载 .so，无 RPC 开销（Standalone 模式） |
| `PluginHostService` | `common/plugin/host/PluginHostService.h` | Model B 出进程宿主：桥接 brpc `PluginRuntimeService` RPC 到 `IPlugin` |
| `GenericDylibPlugin` | `common/plugin/GenericDylibPlugin.h` | Model B 通用 wrapper，通过 `model_info.json` 零代码适配预编译 .so |
| `IPlugin` | `common/plugin/IPlugin.h` | 插件接口定义 |
| `ConfigLoader` | `common/config/ConfigLoader.h` | YAML 配置加载器 |
| `PluginMetaStore` | `common/plugin/PluginMetaStore.h` | ZIP 插件元数据存储（plugin_id → model_info.json + catalog id），线程安全 |
| `PluginUtils` | `common/plugin/PluginUtils.h` | 插件工具函数：ZIP 解压、plugin.yaml 自动生成、model_id 计算、算法名推导 |
| `PluginWatcher` | `common/plugin/PluginWatcher.h` | 基于 inotify 的插件目录热加载监控，支持 .zip 热添加和目录热删除 |
| `BenchmarkCatalog` | `common/plugin/BenchmarkCatalog.h` | 解析 PROPOGATION.json / REVERBERATION.json 等评测目录，6 字段联合匹配关联 catalog id 到 ZIP 插件 |
| `DylibLoader` | `common/plugin/DylibLoader.h` | 安全 dlopen 封装，前置诊断（ELF + CPU flags）+ 临时 SIGILL/SIGSEGV 处理器 |
| `WorkerApp` | `worker/WorkerApp.h` | Worker 装配：加载插件目录、注册 Master、启动 `WorkerServiceImpl` |
| `WorkerSchedulerClient` | `worker/runtime/WorkerSchedulerClient.h` | 向 Master 发起注册/注销 RPC |
| `WorkerServiceImpl` | `worker/service/WorkerServiceImpl.h` | 接收 Master 的 `ExecuteJob`，转发给 `PluginRuntimeManager` |
| `PluginRuntimeManager` | `worker/PluginRuntimeManager.h` | 插件进程生命周期、按 plugin_id/algorithm 路由 Execute、重试与健康恢复 |
| `PluginProcessLauncher` | `worker/PluginProcessLauncher.h` | `posix_spawn` 拉起 Model A 插件进程 |
| `PluginRegService` | `standalone/PluginRegService.h` | 接收 PluginHost 的 RegisterModel / UnregisterModel RPC，含 Handshake 验证 |
| `ModelRegistry` | `standalone/ModelRegistry.h` | 线程安全路由表：plugin_id → port + function → plugin_id 反向索引 |
| `WorkerComponent` | `standalone/WorkerComponent.h` | Worker 角色组件：整合 ModelRegistry + PluginRegService + ChannelPool + catalog 匹配 |
| `WorkerComponentExecutor` | `standalone/WorkerComponentExecutor.h` | 基于 `WorkerComponent` 的 `JobExecutor` 实现 |
| `AlgorithmRegistry` | `common/algorithm/AlgorithmRegistry.h` | Standalone 模式静态算法注册表 |
| `JobModel` | `common/JobModel.h` | `JobStatus`、`ErrorCode` 等公共模型定义 |
| `AppConfig` | `common/config/AppConfig.h` | YAML 配置结构体（Master / Worker / Standalone / Logging） |
| `PluginConstants` | `common/plugin/PluginConstants.h` | 插件协议版本、错误码、安装路径常量 |

## 调用链

### 分布式模式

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

### 单机模式（Standalone）

```mermaid
flowchart LR
  Client[HTTP_Client]
  MasterHttp[MasterServiceImpl]
  JD[JobDispatcher]
  WCE[WorkerComponentExecutor]
  WC[WorkerComponent]
  MR[ModelRegistry]
  PH[PluginHost 进程]

  Client -->|HTTP| MasterHttp
  MasterHttp --> JD
  JD -->|WorkerComponentExecutor| WCE
  WCE -->|plugin_id| WC
  WC -->|Lookup| MR
  MR -->|port| WC
  WC -->|brpc RPC| PH
```

Standalone 模式复用 `MasterServiceImpl`，默认通过 `WorkerComponentExecutor` → `WorkerComponent` → `ModelRegistry` 路由到外部 PluginHost 进程执行，也可回退到 `LocalJobExecutor` → `PluginRuntimeDylib` 进程内 dlopen 执行。

## 相关文档

- [architecture.md](architecture.md) — 总体架构与插件协议
- [developer-guide.md](developer-guide.md) — 开发者流程
- [config-reference.md](config-reference.md) — YAML 配置参考
