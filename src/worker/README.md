# Worker 模块

Worker 接收 Plugin Process 主动注册，维护实时租约和多实例路由，并向 Master 暴露
`WorkerExecutionService`。

## 核心组件

| 组件 | 文件 | 职责 |
|---|---|---|
| `WorkerApp` | `WorkerApp.*` | 装配组件并启动插件注册和 Worker 执行 RPC |
| `WorkerExecutionServiceImpl` | `Service/WorkerExecutionServiceImpl.*` | 实现 `StartTask`、`GetTask`、`CalculateTask` |
| `WorkerComponent` | `WorkerComponent.*` | 插件路由、Channel、同步计算、异步任务和健康探测 |
| `TaskCoordinator` | `Task/TaskCoordinator.*` | 固定插件实例并轮询 Execution 状态 |
| `WorkerSchedulerClient` | `Runtime/WorkerSchedulerClient.*` | 注册 Worker、上报完整快照和 Job 事件 |
| `PluginRegService` | `PluginManager/PluginRegService.*` | 注册、反向 Handshake、续租和注销 |
| `PluginRegistry` | `PluginManager/PluginRegistry.*` | `route_key` 到未过期插件实例的实时索引 |
| `PluginMetadataStore` | `PluginManager/PluginMetadataStore.*` | 旧 HTTP 查询和展示元数据 |

插件使用 `plugin_id + instance_id` 主动续租，不使用 `generation` 或 `lease_token`。Worker 仍执行周期性
`HealthCheck` 以加速发现不可达实例，但健康成功不延长租约。

Worker 产品代码和测试均不依赖 `dcp_master_core`。
