# src/master — Master 服务

Master 提供北向 HTTP API、维护 Worker 能力目录，并把同步计算或异步 Job 路由到持有目标 `route_key` 的
Worker。可执行文件为 `dcp_master`。

## 架构

```text
MasterApp
  ├── MasterHttpGateway       北向 HTTP，新旧路由 Adapter
  ├── WorkerControlGateway    Worker 注册、快照和 Job 事件
  ├── JobManager              异步 Job 生命周期与 Worker 失效收敛
  ├── JobRegistry             Job 状态投影与并发不变量
  ├── WorkerRouter            route_key 选择与固定 Worker 调用
  ├── WorkerClient            远程 Worker RPC Adapter
  ├── WorkerDirectory         实时 Worker 能力和负载目录
  └── WorkerChannelPool       endpoint 直连 Channel 缓存
```

## HTTP API

```text
POST /api/dcp/v1/plugins/{route_key}/calculate
POST /api/dcp/v1/jobs/calculate              # 兼容旧 id + input_payload envelope
POST /api/dcp/v1/plugins/{route_key}/jobs
GET  /api/dcp/v1/jobs/{job_id}
GET  /api/dcp/v1/jobs/status?job_id=...
GET  /api/dcp/v1/algorithms
GET  /api/dcp/v1/models
```

新计算和创建 Job 的请求体均为插件 JSON 原文。`route_key` 是唯一执行路由；旧同步入口只在 HTTP 边界将
顶层 `id` 解释为 `plugin_id`，解析 `route_key` 并剥离该字段，不恢复旧异步提交入口。

## 配置

`MasterApp.cpp::LoadMasterProcessConfig` 使用公共 `YamlReader` 读取 Master 字段并执行业务校验。

```yaml
master:
  port: 8710
  worker_control_port: 8711
  channel:
    connect_timeout_ms: 3000
    timeout_ms: 120000
    max_retry: 3
```

内部 Master ↔ Worker Proto 不承诺滚动兼容，相关进程必须协调升级。
