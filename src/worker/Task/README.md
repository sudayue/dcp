# Worker Task

Task 子模块是 Worker 的统一任务业务边界：

- `TaskService` 负责同步/异步执行、共享容量、异步绑定、状态轮询和终态事件；
- `TaskRpc` 只做 MasterWorker Proto 与内部命令/结果之间的转换；
- 任务接纳时固定 Plugin 实例，执行中不重新选择实例；
- 终态结果正文按保留时间和数量清理，最小 jobId/指纹/首次响应记录保留到服务停止，保证重试幂等；
- Plugin 路由、租约和 Channel 只由 `src/worker/Plugin/` 维护，Task 层不保存第二份实时路由。

同步与异步任务共用 `maxTasks`，Stop 会拒绝新请求、终结未完成绑定并等待在途分发和 Permit 排空。
