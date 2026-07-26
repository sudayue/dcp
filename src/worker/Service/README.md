# Worker Service

`WorkerExecutionServiceImpl` 是 Master ↔ Worker 执行 Proto 的薄适配层：

- 三个执行入口先精确校验 `expected_worker_instance_id`，拒绝空身份或已切换的 Worker 实例；
- `CalculateTask` 转交 WorkerComponent 执行同步计算；
- `StartTask` 创建绑定到固定插件实例的异步任务；
- `GetTask` 返回 Worker 对 Plugin Execution 的当前投影。

路由、租约和任务状态不保存在 Service 层。

同步和异步入口最终都从同一个 `ExecutionCapacity` 获取 Permit，因此 Service 不维护第二套并发计数，也不通过
错误消息文本推断失败类型。所有失败由 `WorkerExecutionFailureReason` 映射为协议状态。
