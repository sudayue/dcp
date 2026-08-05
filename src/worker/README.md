# src/worker — Worker 服务

Worker 接收 Plugin Process 主动注册，维护实时租约和多实例路由，并向 Master 提供任务 RPC、完整快照和 Job 事件。可执行文件为 `dcp_worker`。

## 组件

| 组件 | 路径 | 职责 |
|---|---|---|
| `WorkerApp` | `App/` | 生命周期状态机、组件装配和失败回滚 |
| `PluginDirectory` | `Plugin/` | Plugin 实例、租约、路由和精确驱逐 |
| `PluginClient` | `Plugin/` | 对固定 Plugin 实例发起 Runtime RPC |
| `PluginService` | `Plugin/` | 注册、续租、健康探测和快照视图 |
| `PluginRegistrationRpc` | `Plugin/` | Plugin 注册协议适配 |
| `TaskService` | `Task/` | 同步/异步执行、容量、状态和轮询 |
| `TaskRpc` | `Task/` | Master 到 Worker 的协议适配 |
| `MasterSession` | `Master/` | Worker 注册、快照、事件和恢复 |

## 关键不变式

- 实时路由只来自 `PluginDirectory`，SQLite 不参与调度。
- 任务接纳时固定 Worker 实例和 Plugin 实例，不在执行途中漂移。
- 同步与异步任务共用并发容量。
- Stop 拒绝新任务、发布已接纳任务终态并等待在途分发退出。
- Plugin 驱逐使用完整实例令牌，旧健康结果不能删除新实例。
- `MasterSession` 先停止快照生产，再刷新终态事件，最后注销。

Worker 产品代码和测试不依赖 `dcp_master_core`。
