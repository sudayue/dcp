# DCP Master 后续整改调研记录

## 当前事实

- 当前基线提交：`7dc7083 fix(master): 补齐查询错误响应并同步文档`。
- `worker_execution.proto` 的 `StartTaskRequest`、`CalculateTaskRequest`、`GetTaskRequest` 尚未携带预期 Worker 实例 ID。
- `WorkerRouter` 在发起调用前通过 `WorkerDirectory::IsWorkerAvailable(endpoint, instanceId)` 检查会话，但检查与 RPC 之间仍存在 endpoint 被新实例接管的窗口。
- `WorkerClient` 已经持有包含 `endpoint + workerInstanceId` 的 `WorkerDispatchTarget`，无需增加新的 Master 侧身份来源。
- `WorkerExecutionServiceImpl` 当前只持有 `WorkerComponent*`，需要由 `WorkerApp` 注入其已有的 `m_workerInstanceId`。
- Master ↔ Worker 内部 Proto 不承诺滚动升级兼容，因此可以对空 `expected_worker_instance_id` 采用拒绝语义。
- `WorkerDirectory::SelectRoute()` 生产代码无调用方，现有调用集中在 WorkerDirectory 与 Standalone 测试；生产路径使用可区分 `kNotFound`、`kUnavailable` 的 `SelectRouteForTask()`。
- `JobManager::StartJob()` 在 Registry 插入失败时返回刚生成的 Job ID；注入重复生成器时，该 ID 可能属于已有任务。
- `JobIdGenerator` 已可注入，能够编写无随机性的冲突测试。
- `docs/architecture.md` 仍提及当前不存在的 `MasterConfig.cpp`、`WorkerConfig.cpp`、`StandaloneConfig.cpp`。

## 推荐错误语义

| 场景 | OperationCode | 原因 |
|------|---------------|------|
| expected ID 为空 | `INVALID_ARGUMENT` | 请求缺少必需身份约束 |
| expected ID 与当前实例不匹配 | `UNAVAILABLE` | 固定目标会话已失效，不应由新实例执行 |
| Job ID 冲突重试耗尽 | `INTERNAL_ERROR` | 服务端无法建立唯一 Job 记录 |

## 必须保持的既有语义

- StartTask 失败不跨 Worker 重试。
- Job 创建前先建立固定 `WorkerBinding`，成功插入后才分发。
- 路由不存在返回 `NOT_FOUND`，存在可用能力但满载返回 `UNAVAILABLE`。
- 提前到达的终态事件不被后续分发失败覆盖。
- 主动刷新不修改 accepted event revision。
- Standalone 本地 Worker 不受分布式快照 TTL 影响。
- 同负载 Worker 轮询策略不变。

## 工作区边界

实施前必须重新执行 `git status --short`。当前 DCP 工作区仍有用户未提交内容，至少包括：

- `.gitignore`
- `config/PROPOGATION.json`
- `config/model_info.json`
- `docs/DCPMaster模块重构代码审查报告.md`

不得覆盖、格式化、暂存或提交这些无关文件。
