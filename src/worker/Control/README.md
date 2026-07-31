# Worker Control

Control 目录保存 Worker 与 Master 控制面的 RPC Adapter、一致性物化状态和异步上报组件，不拥有插件实时路由或任务状态机。

| 文件 | 职责 |
|------|------|
| `MasterControlClient.*` | Master 控制面 RPC Adapter，返回统一本地结果 |
| `RegistrationRecovery.*` | 快照会话丢失时的类型化条件恢复协议 |
| `SnapshotState.*` | 在同一锁域内物化插件能力和负载 |
| `SnapshotReporter.*` | 防抖、心跳、有界退避和快照重放 |
| `JobEventDispatcher.*` | 有界、非阻塞、终态优先的 JobEvent 投递 |

Reporter 与 Dispatcher 均返回明确的 Start 结果，等待可被 Stop 唤醒，并在 Worker 注销前完成 join。
