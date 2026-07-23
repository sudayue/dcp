# DCP Master 模块重构发现

## 需求

- 按 `docs/Master模块重构执行方案.md` 完整实施。
- 保持 HTTP、Proto、Worker、Standalone 和 Job 可观测语义。
- 每个阶段增加有效测试，并执行构建与测试门禁。
- 最终删除 `RouteJobCoordinator`，完成两轴代码审查并提交本次改动。
- 修复后续审查报告确认的四项行为问题：失败 Job 可查询性、Standalone TTL、注销身份校验、主动刷新兼容性。
- 完成最新审查建议的最终收尾：QueryJob 非法 JSON 响应体和 Master 路由文档同步。

## 已知工作区边界

- `.gitignore`、`config/PROPOGATION.json` 已有用户修改。
- `config/model_info.json` 是用户未跟踪文件。
- `docs/DCPMaster模块重构代码审查报告.md` 是用户未跟踪文件，不纳入本轮提交。
- 上一个 `.planning/common-refactor` 计划已完成，保留不改。

## 研究发现

- 当前 Master 核心源文件仅有 `MasterApp`、两个 Gateway、`RouteJobCoordinator`、`WorkerDirectory` 和 `WorkerChannelPool`，重构是对现有单一协调器的职责拆分。
- `RouteJobCoordinator` 当前同时拥有路由、远程调用回调、Job Map/锁、事件投影和失效扫描线程。
- `MasterApp` 直接构造 Worker RPC Lambda；`StandaloneApp` 直接构造进程内 Lambda，这是 `WorkerExecutionPort` 的两个实际 Adapter。
- 当前测试目标为 `dcp_master_route_job_coordinator_test`，需在分阶段迁移为 WorkerRouter/JobRegistry/JobManager 公开 seam 测试。
- `src/master/CMakeLists.txt` 将所有 Master 实现放入 `dcp_master_core`；Standalone 通过链接 `dcp_master_core + dcp_worker_core` 复用。
- 当前 HEAD 为 `82384d5`；工作区存在用户无关改动，不得纳入本次提交。
- 基线 Debug 构建成功，27/27 全量测试通过；后续回归以此为比较基准。
- 方案要求按十个可编译阶段迁移；本次持久化计划将它们合并为七个交付阶段，但仍按原方案的依赖顺序和每阶段门禁执行。
- 方案的关键并发顺序是：Job 事件先校验绑定，再处理重复/终态，最后检查 Worker 有效性；Standalone 必须等 Worker 内部线程停止后才解绑 JobEvent 回调。
- WorkerDirectory 新索引不得改变现有语义：仅有过期 Worker 提供 route 时返回 `NOT_FOUND`；存在未过期 Worker 但全部满载/被排除时返回 `UNAVAILABLE`。
- `WorkerControlGateway::ReportWorkerSnapshot` 当前无条件回显请求 revision，旧 revision/冲突时不是 Master 实际接受值，与方案中唯一附带 Bug 修复完全对应。
- Master 远程 GetTask Lambda 当前在 RPC 未失败时直接设 `fetched=true`，未检查 `response.status()` 和任务状态是否有效；`WorkerClient` 迁移时须按方案收紧为有效快照才设 true。
- `StandaloneApp::Stop` 当前先释放 HTTP Gateway、停止协调器，再调用 `WorkerComponent::StopAll()`；而 Worker 的 `StopAll()` 会先停止并 Join 任务监控，因此新顺序必须保持事件回调与 JobManager 存活到 `StopAll()` 返回。
- `WorkerDirectory` 当前通过全表遍历选路，且 `WorkerDispatchTarget` 带有下游未使用的 `snapshotRevision`；方案要求增加 route 反向索引并去掉该无关字段。
- Worker 执行 Proto 的 `GetTaskResponse` 同时包含 `OperationStatus`、`JobState` 和 progress；WorkerClient 只有在 RPC 成功、status=OK、state 非 UNSPECIFIED 且 progress≤100 时才能将 `fetched` 设为 true。
- `RouteWorkerTestServer` 已提供真实 brpc `WorkerExecutionService` 测试 Adapter，现有 HTTP/E2E 可继续覆盖 WorkerClient 成功路径；定向单测需补齐默认与失败转换。
- Standalone Adapter 可直接调用 `WorkerComponent::StartTask/CalculateTask`，两者均通过 Proto `OperationStatus` 表达业务失败；Adapter 不应改写返回码或引入 brpc。
- `WorkerComponent::StopAll()` 内部首先停止并 Join TaskMonitor，因此 Standalone 在 `StopAll()` 返回后解绑 TaskEvent 回调即满足“内部任务线程已退出”的生命周期条件。

## 技术决策

| 决策 | 理由 |
|------|------|
| 设计方案中列出的公开接口即为已确认 TDD seam | 用户明确要求执行经多轮评审的方案 |
| 快照响应通过 WorkerDirectory 查询当前 revision | 只有目录在同一把锁下拥有实际接受状态，Gateway 不应自行推断 |
| WorkerClient 只持有 WorkerChannelPool 非拥有引用 | Channel 缓存仍由组合根唯一持有，不建立第二套缓存；MasterApp 保证 Pool 比 Client 长寿 |
| WorkerDirectory 在同一临界区同步主表与 route 反向索引 | 快照更新、实例替换和注销必须是原子状态转换，且不在锁内执行外部回调/RPC |
| JobRegistry 不在锁内查询 WorkerDirectory | JobManager/过渡协调器先取 Worker 可用性快照，Registry 仍在自己的单一临界区内按“绑定→重复/终态→Worker 有效性→状态”顺序原子应用 |
| Worker 失效扫描先按 WorkerSession 去重 | 每个唯一会话只检查一次目录，再由 Registry 一次遍历失败 Job，复杂度为 O(J+S) |
| Gateway 不跨越应用服务边界 | MasterHttpGateway 仅依赖 WorkerRouter/JobManager/WorkerDirectory；WorkerControlGateway 仅依赖 JobManager/WorkerDirectory |
| 组合根按依赖逆序释放 | Server Join 前保留 Gateway；JobManager Stop 前保留 Router/Registry；Standalone StopAll 返回后再解绑事件回调 |
| 路由选择失败创建无绑定 FAILED 记录 | 保留旧 API 的 jobId 可查询语义，同时不破坏 PENDING 必须固定 WorkerSession 的不变量 |
| Standalone 使用无限本地快照 TTL | 本地 Worker 与 App 同生命周期，不模拟分布式网络租约，也不新增心跳线程 |
| UnregisterWorker 精确匹配 WorkerSession | endpoint 与 worker_instance_id 均为协议身份，空 instanceId 不得作为通配符 |
| 主动刷新与事件校验保持不同错误文本规则 | 旧主动刷新允许 FAILED 空错误文本，事件路径继续要求 FAILED 事件携带错误文本 |
| 当前 REST 映射是文档唯一事实来源 | 清理已删除的 plugin_id、jobs/submit、jobs/calculate 路径以及不存在的 MasterConfig.cpp 描述 |

## 遇到的问题

- 极端 `std::chrono::milliseconds` 直接与 `steady_clock::duration` 比较会在跨精度转换时溢出；非正值应立即过期，超大正值先判断时钟可表示上限再安全转换。

| 问题 | 解决方案 |
|------|---------|
