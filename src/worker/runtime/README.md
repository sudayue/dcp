# runtime — WorkerSchedulerClient Worker 调度客户端

Worker 向 Master 注册、心跳维持和结果回传的客户端。

## 关键文件

| 文件 | 职责 |
|------|------|
| `WorkerSchedulerClient.h` / `.cpp` | 向 Master 注册 Worker（`RegisterWorker`）、上报支持的算法、回传执行结果 |

## 文档

- [docs/architecture.md](../../../docs/architecture.md)
