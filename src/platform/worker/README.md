# src/platform/worker — Worker 服务

Worker 接收 Plugin Process 主动注册，维护心跳有效的多实例路由，并向 Master 提供异步转发的任务 RPC 和 Plugin 集合报告。可执行文件为 `dcp_worker`。

## 组件

| 组件 | 路径 | 职责 |
|---|---|---|
| `WorkerApp` | `App/` | 生命周期状态机、组件装配和失败回滚 |
| `PluginDirectory` | `Plugin/` | Plugin 实例、心跳超时、路由和精确驱逐 |
| `PluginClient` | `Plugin/` | 对固定 Plugin 实例发起 Runtime RPC |
| `PluginService` | `Plugin/` | 注册、心跳、超时清理和投影视图 |
| `TaskService` | `Task/` | 异步执行、请求 Permit 与本地容量控制 |
| `WorkerExecutionRpc` | `Task/` | Master 到 Worker 的 v3 延后回包协议适配 |
| `MasterSession` | `Master/` | Worker v3 注册、心跳、发布报告和恢复 |

## 关键不变式

- 实时路由只来自 `PluginDirectory`，SQLite 不参与调度。
- 任务接纳时固定 Worker 实例和 Plugin 实例，不在执行途中漂移。
- Stop 拒绝新任务并等待在途计算及完成回调尾部退出。
- Plugin 驱逐使用完整实例令牌，旧心跳或延迟失败不能删除新实例。
- `MasterSession` 使用 `endpoint + instance_id` 对 Worker 状态修改做 fencing。

Worker 产品代码和测试不依赖 `dcp_master_core`。
