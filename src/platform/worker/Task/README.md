# Worker Task

Task 子模块是 Worker 的统一任务业务边界：

- `TaskService` 负责异步转发和本地共享容量控制；
- `WorkerExecutionRpc` 只做 v3 Proto 与执行值/结果之间的转换；
- 请求接纳时固定 Plugin 实例，执行中不重新选择实例；
- Plugin 路由、心跳时效和 Channel 只由 `src/platform/worker/Plugin/` 维护，Task 层不保存第二份实时路由。

任务使用 `maxTasks` 作为容量上限；Stop 会拒绝新请求并等待在途 Permit 和完成回调尾部排空。
