# runtime — JobRuntime 作业生命周期管理

管理单个作业的完整生命周期：接收 → 调度 → 执行 → 结果回传 → 清理。

## 关键文件

| 文件 | 职责 |
|------|------|
| `JobRuntime.h` / `.cpp` | 作业状态机：`pending` → `running` → `completed` / `failed`；结果同步等待（`SyncResult::Wait`） |

## 并发模型

- `JobRuntime` 内部使用 `mutex` + `condition_variable` 实现结果同步
- 通过 `CompletionCallback` 机制消除 Calculate 竞态条件

## 文档

- [docs/architecture.md](../../../docs/architecture.md)
- [docs/source-modules.md](../../../docs/source-modules.md)
