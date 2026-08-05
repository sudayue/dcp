# src — 源码根目录

| 子目录 | 说明 |
|---|---|
| [common/](common/) | Proto、配置读取、日志、身份与协议校验等基础能力 |
| [master/](master/) | HTTP、Job 编排、Worker 状态与南向 RPC |
| [worker/](worker/) | Plugin 注册/租约、任务执行与 Master 会话 |
| [plugins/](plugins/) | Plugin SDK、共享 Runtime、ModelHost 与 PluginHost |
| [standalone/](standalone/) | 组合正式 `MasterApp` 与 `WorkerApp` 的单机入口 |

执行链、依赖方向和状态边界见 [系统架构](../docs/architecture.md)。
