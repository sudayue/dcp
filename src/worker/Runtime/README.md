# Worker Runtime

Runtime 目录保存 Worker 的一致性物化状态和异步南向上报组件，不拥有插件实时路由或任务状态机。

## 关键文件

| 文件 | 职责 |
|------|------|
| `WorkerSchedulerClient.*` | Master 控制面 RPC Adapter，返回统一本地结果；超时、重试与健康检查由 Options 注入 |
| `WorkerSnapshotState.*` | 在同一锁域内物化插件能力和负载，内容变化才递增 revision |
| `WorkerSnapshotReporter.*` | 防抖、心跳、有界退避；NOT_FOUND 时条件恢复注册并重放同一快照 |
| `WorkerJobEventDispatcher.*` | 按 Job revision 合并事件，以终态优先的有界队列和显式 RPC deadline 非阻塞投递 |
| `WorkerRegistrationRecovery.*` | 快照会话丢失时的类型化条件恢复协议 |

Reporter 与 Dispatcher 均返回明确的 Start 结果，等待可被 Stop 唤醒，并在 Worker 注销前完成 join。

## 文档

- [docs/architecture.md](../../../docs/architecture.md)
