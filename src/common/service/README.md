# service — 公共服务接口

本目录为 DCP 公共服务接口层，供 Master 和 Worker 共用。

## 关键接口

| 接口 | 定义位置 | 说明 |
|------|----------|------|
| `MasterHttpService` | `src/common/proto/MasterHttp.proto` | Master HTTP + RPC 服务定义 |
| `WorkerService` | `src/common/proto/scheduler.proto` | Worker RPC 服务定义（`ExecuteJob`） |
| `PluginRuntimeService` | `src/common/proto/plugin_runtime.proto` | Worker ↔ Plugin Process 协议 |

## 文档

- [docs/architecture.md](../../../docs/architecture.md)
- [src/common/proto/README.md](../proto/README.md)
