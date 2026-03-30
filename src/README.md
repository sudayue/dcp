# src — 源码根目录

| 子目录 | 说明 |
|--------|------|
| [common/](common/) | 共享库 `dcp_common`：Proto、模型、插件运行时、调度接口等 |
| [master/](master/) | Master 可执行文件 `dcp_master`：HTTP、`JobRuntime`、向 Worker 下发任务 |
| [worker/](worker/) | Worker 可执行文件 `dcp_worker`：插件进程、`WorkerService` |
| `algorithm/` | 外部算法树（独立维护）；平台侧不依赖其作为业务入口 |

源码模块总览（Proto 与调用链、关键类表）见 [docs/source-modules.md](../docs/source-modules.md)。
