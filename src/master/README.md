# src/master — Master 服务

对外 HTTP API、作业生命周期管理、Worker 调度，可执行文件 **`dcp_master`**。

## 职责

- **北向 HTTP API**：`SubmitJob`、`Calculate`（同步）、`QueryJob`、`ListAlgorithms`、`ListModels`
- **南向 RPC API**：`RegisterWorker`、`UnregisterWorker`（Worker 注册/注销）
- **插件管理 API**：`LoadPlugin`、`UnloadPlugin`、`ListPlugins`（运行时动态管理）
- **作业调度**：根据算法名选择 Worker，通过 brpc RPC 下发执行
- **状态管理**：内存作业状态（`JobRuntime`）+ Worker 注册表（`WorkerRegistry`）

## 架构

```
MasterApp
  └── MasterServiceImpl（统一服务入口）
        ├── HTTP API     →  POST /api/dcp/v1/jobs/submit  (异步提交)
        │                   POST /api/dcp/v1/jobs/calculate (同步计算)
        │                   GET  /api/dcp/v1/jobs/status    (查询状态)
        │                   GET  /api/dcp/v1/algorithms     (算法列表)
        │                   GET  /api/dcp/v1/models         (模型元数据)
        ├── RPC API      →  RegisterWorker / UnregisterWorker（南向）
        ├── Plugin API   →  LoadPlugin / UnloadPlugin / ListPlugins
        ├── JobRuntime          — 作业状态管理（内存 + 定时清理）
        ├── JobDispatcher       — 异步分发引擎（bthread）
        ├── WorkerRegistry      — Worker 注册表（文件 + 内存）
        ├── DispatchChannelManager — RPC Channel 工厂（负载均衡 + 熔断）
        └── Metrics             — bvar 指标采集

  brpc::Server（HTTP + RPC 同端口）
```

## 目录说明

- **顶层**：`MasterApp`（生命周期管理）、`Metrics`（bvar 指标）
- **`service/`**：`MasterServiceImpl`（核心服务）、`JobDispatcher`（分发引擎）、`WorkerRegistry`（注册表）、`DispatchChannelManager`（Channel 工厂）
- **`runtime/`**：`JobRuntime`（作业状态管理）

## 关键源文件

| 文件 | 职责 |
|------|------|
| `MasterMain.cpp` | 入口：解析 `--config` → 加载 AppConfig → 创建 MasterApp |
| `MasterApp.h/cpp` | 应用生命周期：注册 MasterService、RESTful 路由、brpc::Server 启停 |
| `service/MasterServiceImpl.h/cpp` | 核心服务：HTTP/RPC 统一入口，作业提交与查询、Worker 管理、插件管理 |
| `service/JobDispatcher.h/cpp` | 异步分发：为每个作业启动 bthread，调用 JobExecutor 执行，回调 JobRuntime |
| `service/WorkerRegistry.h/cpp` | Worker 注册表：`workers.list` 文件 + 内存 `endpoint → algorithms` 映射 |
| `service/DispatchChannelManager.h/cpp` | Channel 工厂：`file://` 命名服务 + 轮询负载均衡 + 熔断 + 健康检查 |
| `runtime/JobRuntime.h/cpp` | 作业状态：内存管理，数量淘汰（FIFO）+ TTL 定时清理（10s 周期） |
| `Metrics.h/cpp` | bvar 指标：提交/成功/失败计数、延迟直方图、RPC 失败计数、Worker 数量 |

## HTTP API 路由

```
POST /api/dcp/v1/jobs/submit     → SubmitJob       (异步提交，返回 job_id)
POST /api/dcp/v1/jobs/calculate  → Calculate       (同步计算，阻塞等待结果)
GET  /api/dcp/v1/jobs/status     → QueryJob        (查询作业状态)
GET  /api/dcp/v1/algorithms      → ListAlgorithms  (列出所有可用算法)
GET  /api/dcp/v1/models          → ListModels      (列出 ZIP 插件模型元数据)
```

> **注意**：brpc 的 RESTful URL 映射不支持声明 HTTP Method，所有映射的 URL 对所有 HTTP Method
> 都是开放的。上表中标注的 GET/POST 仅为推荐的客户端约定，服务端不做强制限制。
> 如需 Method 白名单控制，请在 Nginx 等反向代理层配置。

## 作业生命周期

```
SubmitJob                          Calculate（同步）
  │                                  │
  ├─ 生成 job_id (UUID)             ├─ 生成 job_id
  ├─ JobRuntime::CreateJob()        ├─ JobRuntime::CreateAsyncJob()
  ├─ JobDispatcher::Dispatch()      ├─ JobDispatcher::Dispatch()
  │   └─ bthread:                     │   └─ bthread:
  │       ├─ Executor::Execute()      │       ├─ Executor::Execute()
  │       └─ JobRuntime::CompleteJob()│       ├─ JobRuntime::CompleteJob()
  └─ 返回 job_id                      │       └─ 回调 SyncResult::Signal()
                                      └─ 阻塞等待 SyncResult → 返回 result
```

作业完成后保留在内存中（`maxCompletedJobs` 限制，FIFO 淘汰），或 TTL 超时后自动清理。

## 配置

配置通过 `config/dcp.yaml` 加载（CLI 参数 `--config=<path>`）：

```yaml
master:
  port: 8710
  channel:
    connect_timeout_ms: 3000
    timeout_ms: 120000
    max_retry: 3
  calculate_timeout_ms: 120000
  max_completed_jobs: 100
```

## CMake

- `dcp_master_core`（静态库）+ `dcp_master`（可执行文件）
- 依赖：`dcp_common`（公开）— Proto 定义、JobModel、配置、日志
- 详见 [`CMakeLists.txt`](CMakeLists.txt)

## 文档

- [docs/source-modules.md](../../docs/source-modules.md)
- [docs/architecture.md](../../docs/architecture.md)
- [docs/developer-guide.md](../../docs/developer-guide.md)
