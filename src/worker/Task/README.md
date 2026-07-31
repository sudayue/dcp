# Worker Task

Task 目录实现 Worker 的任务执行边界：

- `TaskService` 是 Master ↔ Worker 执行协议的薄适配层，只校验 Worker 实例并映射协议结果；
- `TaskExecutor` 组合任务容量和协调器，借用 `PluginManager` 执行精确路由，不拥有 Plugin 生命周期；
- `TaskCoordinator` 管理异步任务绑定与状态轮询；
- `TaskCapacity` 为同步和异步执行提供共享 Permit 与一致负载快照。

路由、租约和插件 Channel 均封装在 Plugin 子模块，Task 层不维护第二份实时路由。
