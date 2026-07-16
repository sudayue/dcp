# src — 源码根目录

| 子目录 | 说明 |
|--------|------|
| [common/](common/) | 共享目标：`dcp::protocol`、`dcp::config`、`dcp::runtime_support`、`dcp::log` |
| [master/](master/) | Master 可执行文件 `dcp_master`：HTTP、`JobRuntime`、向 Worker 下发任务 |
| [worker/](worker/) | Worker 可执行文件 `dcp_worker`：插件进程、`WorkerService` |
| [standalone/](standalone/) | 单机模式 `dcp_standalone`：复用 JobManager + WorkerComponent 同进程执行 |
| `algorithm/` | 外部算法树（独立维护）；平台侧不依赖其作为业务入口 |
| `plugins/` | 插件源码与清单，含 bellhop 参考实现 |

源码模块总览（Proto 与调用链、关键类表）见 [docs/source-modules.md](../docs/source-modules.md)。
