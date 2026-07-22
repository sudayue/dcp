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

新接口：

```text
POST /api/dcp/v1/plugins/{route_key}/calculate
POST /api/dcp/v1/plugins/{route_key}/jobs
GET  /api/dcp/v1/jobs/{job_id}
```

计算和创建 Job 的请求体均为插件 JSON 原文。迁移期继续保留以下旧接口，并在 Gateway 内转换后分别进入
`WorkerRouter` 或 `JobManager`：

```text
POST /api/dcp/v1/plugins/{plugin_id}/jobs/calculate
POST /api/dcp/v1/plugins/{plugin_id}/jobs/submit
POST /api/dcp/v1/jobs/calculate
POST /api/dcp/v1/jobs/submit
GET  /api/dcp/v1/jobs/status?job_id=...
```

## 配置

`MasterConfig.cpp` 使用公共 `YamlReader` 读取 Master 自己的字段并执行业务校验；`MasterApp.cpp` 不读取文件。

```yaml
master:
  port: 8710
  worker_control_port: 8711
  channel:
    connect_timeout_ms: 3000
    timeout_ms: 120000
    max_retry: 3
```

内部 Master ↔ Worker Proto 不承诺滚动兼容，相关进程必须协调升级。北向旧 HTTP 分支在迁移窗口内保留。
