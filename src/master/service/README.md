# service — Master 服务实现

Master 的核心业务逻辑：HTTP API 处理、Worker 管理、作业调度与分发。

## 关键文件

| 文件 | 职责 |
|------|------|
| `MasterServiceImpl.h` / `.cpp` | 统一服务入口：`SubmitJob` / `Calculate` / `QueryJob` / `RegisterWorker` / `ListAlgorithms` / `LoadPlugin` / `UnloadPlugin` / `ListPlugins` |
| `JobDispatcher.h` / `.cpp` | 作业分发器：选择目标 Worker 并下发 `ExecuteJob` RPC |
| `DispatchChannelManager.h` / `.cpp` | Worker Channel 管理器：维护到各 Worker 的 brpc Channel 连接池 |

## 文档

- [docs/architecture.md](../../../docs/architecture.md)
- [docs/plugin-dynamic-api.md](../../../docs/plugin-dynamic-api.md)
