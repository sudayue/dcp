# 路由迁移兼容策略

## 内部 Proto

Master、Worker 与 Plugin Process 由 DCP 统一发布，内部 Proto 不提供跨版本滚动兼容。涉及
`worker_control.proto`、`worker_execution.proto`、`plugin_registration.proto` 或 `plugin_runtime.proto` 的变更时，
必须协调升级并重启全部 DCP 进程。删除的字段号仍应按 protobuf 规则保留或 `reserved`，避免后续误复用。

## 北向 HTTP

新接口以 `route_key` 为唯一执行路由：

```text
POST /api/dcp/v1/plugins/{route_key}/calculate
POST /api/dcp/v1/plugins/{route_key}/jobs
GET  /api/dcp/v1/jobs/{job_id}
```

迁移期保留旧分支：

```text
POST /api/dcp/v1/plugins/{plugin_id}/jobs/calculate
POST /api/dcp/v1/plugins/{plugin_id}/jobs/submit
POST /api/dcp/v1/jobs/calculate
POST /api/dcp/v1/jobs/submit
GET  /api/dcp/v1/jobs/status?job_id=...
```

旧数值 `id` 被严格转换为 `model/{id}`；旧 `plugin_id` 根据 Worker 快照中的兼容映射转换为 `route_key`，映射
不存在返回 404，存在歧义返回 409。转换后的请求与新接口进入同一个 `RouteJobCoordinator`，不保留第二套
执行实现。

删除旧 HTTP 分支前，应确认客户端已完成迁移，并连续一个发布周期未观测到旧路径流量。

## 模型 ABI

稳定模型 ABI 入口为 `DcpGetModelApiV1`，返回带 `abi_version` 和 `struct_size` 的 `DcpModelApiV1`。ABI 结构只能
尾部扩展；不兼容语义必须发布新入口和新版本。
