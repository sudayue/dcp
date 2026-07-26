# Worker 模块

Worker 接收 Plugin Process 主动注册，维护实时租约和多实例路由，并向 Master 暴露
`WorkerExecutionService`。

## 组合与所有权

`WorkerApp` 是进程组合根和唯一生命周期 owner；`WorkerComponent` 是 Worker 与 Standalone 共同复用的执行内核，
不再额外包装一个只转发调用的 `WorkerRuntime`。实时路由、任务容量、快照和上报分别由有状态组件承担：

| 组件 | 文件 | 职责 |
|---|---|---|
| `WorkerApp` | `WorkerApp.*` | 生命周期状态机、阶段启动/逆序回滚和进程装配 |
| `WorkerExecutionServiceImpl` | `Service/WorkerExecutionServiceImpl.*` | 实现 `StartTask`、`GetTask`、`CalculateTask` |
| `WorkerComponent` | `WorkerComponent.*` | 组合插件目录、共享容量、任务协调和有限并发健康探测 |
| `ExecutionCapacity` | `Task/ExecutionCapacity.*` | 同步与异步执行共享的 Permit 准入和负载快照 |
| `TaskCoordinator` | `Task/TaskCoordinator.*` | 固定插件实例、任务状态机、有界终态保留和有限并发轮询 |
| `PluginRuntimeDirectory` | `PluginManager/PluginRuntimeDirectory.*` | 实时路由、来源 generation、Channel 与实例失效事务 |
| `PluginRegService` | `PluginManager/PluginRegService.*` | 注册、反向 Handshake、续租和注销 |
| `WorkerSnapshotState` | `Runtime/WorkerSnapshotState.*` | 可重放的一致性物化快照 |
| `WorkerSnapshotReporter` | `Runtime/WorkerSnapshotReporter.*` | 快照心跳、退避和条件恢复注册 |
| `WorkerJobEventDispatcher` | `Runtime/WorkerJobEventDispatcher.*` | 有界、非阻塞、按 Job 合并的事件投递 |
| `WorkerSchedulerClient` | `Runtime/WorkerSchedulerClient.*` | Master 控制面 RPC Adapter |
| `PluginMetadataStore` | `PluginManager/PluginMetadataStore.*` | 最后已知描述缓存，不恢复实时路由 |

插件使用 `plugin_id + instance_id` 主动续租，不使用 `generation` 或 `lease_token`。Worker 仍执行周期性
`HealthCheck` 以加速发现不可达实例，但健康成功不延长租约。

Worker 产品代码和测试均不依赖 `dcp_master_core`。

## 并发与停机边界

- TaskMonitor 按插件实例轮转选择任务，受单轮查询预算和固定并发窗口约束。
- HealthProbe 使用固定并发窗口；Stop 设置停止标志后只等待当前窗口内、具有 deadline 的 RPC。
- 任务事件回调只写入有界 Dispatcher，不在 TaskCoordinator 线程内同步访问 Master。
- 停机先停止 RPC 入口和状态生产者，再 join Dispatcher/Reporter，最后注销 Worker，避免注销后恢复注册。

所有控制面、Plugin RPC、Handshake、Reporter 退避和事件队列参数均从 `worker` YAML 段加载；字段与默认值见
`docs/reference.md`。
