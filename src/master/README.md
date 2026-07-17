# src/master — Master 服务

对外 HTTP API、作业生命周期管理、Worker 调度，可执行文件 **`dcp_master`**。

## 职责

- **北向 HTTP API**：`SubmitJob`（异步）、`Calculate`（同步）、`QueryJob`、`ListAlgorithms`、`ListModels`
- **南向 RPC API**：`RegisterWorker`、`UnregisterWorker`（Worker 注册/注销）
- **作业调度**：通过 `plugin_id` 或 ModelManager 的 Model ID 路由，通过 brpc RPC 下发执行
- **状态管理**：内存作业状态（`JobRuntime`）+ Worker 实时快照目录（`WorkerDirectory`）

## 架构

```
MasterApp
  ├── MasterHttpGateway       — 北向 HTTP，端口 8710
  ├── WorkerControlGateway    — 南向 Worker RPC，端口 8711
  ├── JobManager
  │   ├── JobRuntime          — 作业状态管理
  │   ├── JobDispatcher       — 异步分发引擎，只依赖 ExecutionPort
  │   └── Application         — ExecutionPort / ModelIndex / PluginAvailabilityView
  └── Scheduler
      ├── WorkerDirectory     — Worker 插件快照唯一事实源
      ├── WorkerChannelPool   — endpoint Channel 缓存
      └── RemoteJobExecutor   — 远程执行与有限换节点
```

## 目录说明

- **顶层**：`MasterApp`（生命周期与双 Server 装配）
- **`Gateway/`**：北向 HTTP 与南向 Worker 控制协议入口
- **`Application/`**：作业执行、模型索引和插件可用性的应用接口
- **`Job/`**：作业管理、分发和运行时状态
- **`Scheduler/`**：Worker 目录、Channel 池和远程执行
- **`Proto/`**：Master 北向消息与服务定义

## 关键源文件

| 文件 | 职责 |
|------|------|
| `MasterMain.cpp` | 入口：解析 `--config` → 加载 AppConfig → 创建 MasterApp |
| `MasterApp.h/cpp` | 应用生命周期：分别启动北向和 Worker 控制 Server |
| `Gateway/MasterHttpGateway.*` | 北向协议入口与 RESTful 路由 |
| `Gateway/WorkerControlGateway.*` | Worker 注册、注销、快照与控制面校验 |
| `Application/Execution/ExecutionPort.h` | 接收已解析为 `plugin_id` 的执行请求 |
| `Application/Model/ModelIndex.h` | ModelManager 专属 Model ID 索引与模型列表 |
| `Application/Plugin/PluginAvailabilityView.h` | 活动插件算法可用性视图 |
| `Job/JobManager.*` | 作业提交、同步计算、查询和目录读取 |
| `Job/JobDispatcher.*` | 异步分发并回调 JobRuntime |
| `Job/JobRuntime.*` | 作业状态、数量淘汰和 TTL 清理 |
| `Scheduler/WorkerDirectory.*` | Worker/插件实时快照唯一事实源 |
| `Scheduler/WorkerChannelPool.*` | endpoint 直连 Channel 缓存 |
| `Scheduler/RemoteJobExecutor.*` | Master 到 Worker 的远程执行 |

## HTTP API 路由

```
POST /api/dcp/v1/plugins/{plugin_id}/jobs/submit     → SubmitJob       (推荐：body 为插件载荷)
POST /api/dcp/v1/plugins/{plugin_id}/jobs/calculate  → Calculate       (推荐：body 为插件载荷)
POST /api/dcp/v1/jobs/submit                         → SubmitJob       (迁移期旧 envelope 入口)
POST /api/dcp/v1/jobs/calculate                      → Calculate       (迁移期旧 envelope 入口)
GET  /api/dcp/v1/jobs/status                         → QueryJob        (查询作业状态)
GET  /api/dcp/v1/algorithms                          → ListAlgorithms  (列出所有可用算法)
GET  /api/dcp/v1/models                              → ListModels      (列出 ZIP 插件模型元数据)
```

> **注意**：brpc 的 RESTful URL 映射不支持声明 HTTP Method，所有映射的 URL 对所有 HTTP Method
> 都是开放的。上表中标注的 GET/POST 仅为推荐的客户端约定，服务端不做强制限制。
> 如需 Method 白名单控制，请在 Nginx 等反向代理层配置。

## 作业生命周期

```
SubmitJob                          Calculate（同步）
  │                                  │
  ├─ 生成 job_id (UUID)             ├─ 生成 job_id
  ├─ JobRuntime::CreateAsyncJob()   ├─ JobRuntime::CreateAsyncJob()
  ├─ JobDispatcher::Dispatch()      ├─ JobDispatcher::Dispatch()
  │   └─ bthread:                     │   └─ bthread:
  │       ├─ ExecutionPort::Execute() │       ├─ ExecutionPort::Execute()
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
  worker_control_port: 8711
  channel:
    connect_timeout_ms: 3000
    timeout_ms: 120000
    max_retry: 3
  calculate_timeout_ms: 120000
  max_completed_jobs: 100
```

## CMake

- `dcp_master_core`（静态库）+ `dcp_master`（可执行文件）
- 公开依赖：`dcp::protocol`、`dcp::config`、`dcp::runtime_support`、brpc 与北向协议目标
- 私有依赖：`dcp::log`、`dcp::plugin_sdk`、nlohmann-json
- 详见 [`CMakeLists.txt`](CMakeLists.txt)

## 文档

- [docs/source-modules.md](../../docs/source-modules.md)
- [docs/architecture.md](../../docs/architecture.md)
- [docs/developer-guide.md](../../docs/developer-guide.md)
