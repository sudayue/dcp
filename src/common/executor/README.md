# executor — 作业执行器

提供作业执行器抽象接口及其实现，是 Master 复用的核心抽象层。

## 继承体系

```
JobExecutor（抽象接口）
  ├── RpcJobExecutor    → 分布式模式：通过 brpc Channel 向 Worker 下发任务
  └── LocalJobExecutor  → 单机模式：调用 PluginRuntimeInProcess 进程内执行
```

## 关键文件

| 文件 | 职责 |
|------|------|
| `JobExecutor.h` | 作业执行器抽象接口 |
| `RpcJobExecutor.h` / `.cpp` | brpc 远程执行器实现 |
| `LocalJobExecutor.h` / `.cpp` | 本地进程内执行器实现 |

## 文档

- [docs/plugin-architecture.md](../../../docs/plugin-architecture.md) §9 单机模式架构
