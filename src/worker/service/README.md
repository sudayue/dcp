# service — Worker 服务实现

Worker 的核心业务逻辑：接收 Master 下发的 `ExecuteJob`，转发给本地插件进程执行。

## 关键文件

| 文件 | 职责 |
|------|------|
| `WorkerServiceImpl.h` / `.cpp` | 实现 `WorkerService::ExecuteJob`：接收作业 → 查找对应插件运行时 → 转发执行 → 返回结果 |

## 文档

- [docs/architecture.md](../../../docs/architecture.md)
- [docs/plugin-architecture.md](../../../docs/plugin-architecture.md) §7
- [src/common/plugin/README.md](../../common/plugin/README.md)
