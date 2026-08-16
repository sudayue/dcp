# src/master — Master 服务

Master 提供北向 HTTP、维护 Job 投影和 Worker 会话，并通过固定 Worker 实例执行同步或异步任务。可执行文件为 `dcp_master`。

## 组件

```text
MasterApp
├── HttpGateway
├── JobService
├── JobRegistry
├── WorkerService
├── WorkerClient
├── WorkerTaskClient
├── MasterControlV2Rpc
├── WorkerReportRpc
├── RuntimeDb
├── HTTP Server
└── Worker Control Server
```

| 组件 | 路径 | 职责 |
|---|---|---|
| `MasterApp` | `App/` | 生命周期、装配、ready 与逆序停止 |
| `HttpGateway` | `Http/` | HTTP 路由、JSON/Proto 边界和错误映射 |
| `JobService` | `Job/` | 固定 Worker、Start 对账、刷新和失联收敛 |
| `JobRegistry` | `Job/` | Job 状态投影、修订与终态保护 |
| `WorkerService` | `Worker/` | Worker 注册、心跳、原子容量预留、快照和路由视图 |
| `WorkerClient` | `Worker/` | Master 到固定 Worker 的 v2 同步 Calculate 适配 |
| `WorkerTaskClient` | `Worker/` | 迁移窗口内的旧异步 Start/Get RPC 适配 |
| `MasterControlV2Rpc` | `Worker/` | Worker v2 注册、心跳和完整 Plugin 报告适配 |
| `WorkerReportRpc` | `Worker/` | Worker 注册、快照和 Job 事件适配 |
| `RuntimeDb` | `Runtime/` | Worker/Plugin/ready 单向运维投影 |

## HTTP

```text
POST /api/dcp/v1/plugins/{route_key}/calculate
POST /api/dcp/v1/jobs/calculate
POST /api/dcp/v1/plugins/{route_key}/jobs
GET  /api/dcp/v1/jobs/{job_id}
GET  /api/dcp/v1/jobs/status?job_id=...
GET  /api/dcp/v1/algorithms
GET  /api/dcp/v1/models
```

`route_key` 是正式执行键。兼容同步入口只在 HTTP 边界把 `id` 解释为 `plugin_id` 并转换为 `route_key`。

Master 与 Worker 的内部 Proto 不承诺滚动兼容，相关进程必须协调升级。
