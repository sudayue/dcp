# src/master — Master 服务

Master 提供北向 HTTP、维护 Job 状态和 Worker 运行目录，并通过固定 Worker 实例执行同步或异步任务。可执行文件为 `dcp_master`。

## 组件

```text
MasterApp
├── HttpServer
├── HttpGateway
├── JobService
├── JobExecutor
├── JobRegistry
├── WorkerService
├── WorkerClient
├── MasterControlV2Rpc
├── RuntimeDb
└── Worker Control Server
```

| 组件 | 路径 | 职责 |
|---|---|---|
| `MasterApp` | `App/` | 生命周期、装配、ready 与逆序停止 |
| `HttpServer` | `Http/` | cpp-httplib Server 生命周期 |
| `HttpGateway` | `Http/` | HTTP 路由、JSON 和错误映射 |
| `JobService` | `Job/` | 同步/异步共用的原子预留与单次 Calculate 编排 |
| `JobExecutor` | `Job/` | 有界队列、异步并发窗口与安全排空 |
| `JobRegistry` | `Job/` | Job 状态、结果预算与终态保护 |
| `WorkerService` | `Worker/` | Worker 实例/心跳、完整 Plugin 集合、容量预留和路由 |
| `WorkerClient` | `Worker/` | Master 到固定 Worker 的 v2 异步 Calculate RPC |
| `MasterControlV2Rpc` | `Worker/` | Worker 注册、心跳和完整 Plugin 报告 |
| `RuntimeDb` | `Runtime/` | Worker/Plugin/ready 的 best-effort 运维投影 |

## HTTP

```text
GET  /api/dcp/v1/plugins
POST /api/dcp/v1/plugins/{route_key}/calculate
POST /api/dcp/v1/plugins/{route_key}/jobs
GET  /api/dcp/v1/jobs/{job_id}

# 兼容入口
POST /api/dcp/v1/jobs/calculate
GET  /api/dcp/v1/jobs/status?job_id=...
```

`route_key` 是正式执行键。兼容同步入口只在 HTTP 边界把 `id` 解释为 `plugin_id` 并转换为 `route_key`。

Master 与 Worker 的内部 Proto 不承诺滚动兼容，相关进程必须协调升级。Worker runtime fencing 使用 `endpoint + instance_id`；`instance_id` 不进入 HTTP 或 RuntimeDb。
