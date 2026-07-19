# DCP 系统架构

## 进程与职责

DCP 使用 Master + Worker + Plugin Process 三层架构：

| 进程 | 职责 |
|---|---|
| Master | 接收北向 HTTP 请求，维护外部 Job 投影，按 `route_key` 选择 Worker |
| Worker | 接收插件注册，反向 Handshake，维护租约与实例路由，协调同步和异步执行 |
| Plugin Process | 实现 `PluginRuntimeService`，封装算法并主动注册、续租和注销 |
| Standalone | 同进程组合 Master 路由核心与 WorkerComponent，插件仍是外部进程 |

Worker 不扫描、解压或拉起插件进程；插件由 systemd、Kubernetes 或部署脚本管理。

```mermaid
flowchart LR
    Client -->|route_key + JSON| Master
    Master -->|StartTask / CalculateTask| WorkerA[Worker A]
    Master -->|StartTask / CalculateTask| WorkerB[Worker B]
    WorkerA -->|StartExecution / CalculateExecution| PluginX[Plugin X]
    WorkerB -->|StartExecution / CalculateExecution| PluginY[Plugin Y]
    PluginX -->|注册 / 续租 / 注销| WorkerA
    PluginY -->|注册 / 续租 / 注销| WorkerB
    WorkerA -->|完整能力快照与 Job 事件| Master
    WorkerB -->|完整能力快照与 Job 事件| Master
```

## 身份、路由与租约

- `route_key` 是外部可见的逻辑能力标识，也是新执行链唯一的调度键。
- `plugin_id` 是插件包的稳定身份，用于注册身份核对和 Worker 到插件的精确寻址，不承担逻辑能力路由。
- `instance_id` 标识一次插件进程启动。同一 `plugin_id` 可同时存在多个实例。
- 插件使用 `plugin_id + instance_id` 主动续租；协议不使用 `generation` 或 `lease_token`。
- 注册写入路由前，Worker 反连插件执行 Handshake，严格核对插件和实例身份、协议版本及元数据摘要。
- Worker 的周期性 `HealthCheck` 是租约之外的故障加速探测；健康成功不会延长租约，续租仍由插件主动完成。

旧 HTTP 的数值 Model ID 和 `plugin_id` 入口只在 Master HTTP Adapter 中转换为 `route_key`。转换后的同步、
异步执行均进入 `RouteJobCoordinator`；内部 Proto 无滚动兼容要求，发布时必须协调升级 Master、Worker 和插件。

## 同步与异步执行

- 同步计算：Master 选择 Worker 后调用 `CalculateTask`；Worker 选择固定插件实例并调用 `CalculateExecution`，
  响应直接返回 `google.protobuf.Struct`，不创建 Job。
- 异步任务：Master 创建 Job 投影并固定 Worker；Worker 创建 Task 并固定插件实例；Plugin 保存 Execution 状态。
  Plugin 状态由 Worker 轮询，Worker 再以单调事件修订号上报 Master。
- Worker 失联、实例替换或快照过期时，Master 将绑定到该 Worker 的未完成 Job 标记为失败，不跨 Worker 重放。

## Worker 快照

Worker 周期性上报完整快照，包括 `worker_instance_id`、单调 `revision`、支持的 `route_key` 与任务负载。
Master 对重复 revision 幂等处理，拒绝旧 revision；Worker 实例变化时原子替换旧会话。过期快照不参与调度。

SQLite 只保存旧 HTTP 展示所需的兼容元数据，不能恢复实时路由。实时可执行性以 Worker 内未过期的插件租约为准，
Master 调度拓扑以 `WorkerDirectory` 中未过期的完整快照为准。

## 插件实现模式

1. ModelManager：`dcp_model_manager` 加载 `model_info.json + lib/*.so`，模型动态库使用纯 C ABI v1。
2. PluginHost：`dcp_plugin_host` 加载 `plugin.yaml + IPlugin .so`，C++ 对象 ABI 仅支持相同工具链。

两种插件都运行在独立进程，限制执行并发、等待队列、请求载荷和结果大小。RPC 超时不能安全取消已进入第三方
本地代码的线程；永久阻塞由进程监督器探测并重启。

## 可观测性

brpc `/vars` 暴露注册、续租、Handshake、健康探测、驱逐、快照、队列和执行指标。结构化日志应带入适用的
`job_id`、`route_key`、`plugin_id`、`instance_id`、`worker_instance_id`、`revision` 和错误码；禁止记录完整
业务载荷。
