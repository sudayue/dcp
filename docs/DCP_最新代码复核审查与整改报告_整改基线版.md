# DCP 最新代码复核审查与整改报告（可执行基线版）

> ⚠️ **REFERENCE_ONLY**（P-1 对账 2026-07-30）：本文为 HEAD `618aeb3` 时的历史复核快照，不作为当前实施依据。当前权威为 v3.1/v2.1，对账见 `docs/refactor/reconciliation.md`。

## 1. 文档定位

本报告基于 `HEAD 618aeb3`，用于直接指导后续整改、拆分提交和验收，不再保留“二选一”或仅描述方向的方案。

本轮只修订整改方案，不表示下列代码问题已经完成。历史五项问题已经复核通过：

- 路由失败创建可查询的 FAILED Job；
- Standalone Worker 使用无限快照 TTL；
- Worker 注销精确匹配 instance ID；
- FAILED 主动刷新允许空错误文本；
- Worker RPC 携带并校验预期 instance ID，消除检查与调用之间的 TOCTOU。

当前待办为：3 个 Master 收尾缺陷、4 个 Master 工程项、5 个 Worker 重构项和 1 个格式门禁项。

## 2. 已验证基线

验证日期：2026-07-26。

已执行结果：

| 项目 | 结果 |
|---|---|
| Debug 构建 | 通过 |
| Release 构建 | 通过 |
| Debug 测试 | 33/33 通过 |
| Release 测试 | 33/33 通过 |
| `git diff --check` | 通过 |
| Shell 语法检查 | 通过 |
| `clang-format --dry-run --Werror` | 失败，见第 9 节 |

上述验证是在包含用户现有 `config/` 和文档修改的工作区执行的，不能只用 HEAD 表示完整工作区状态。后续每个 Phase 必须在提交说明中记录：HEAD、`git status --short`、实际命令和结果，不得只写“已验证”。

## 3. 已确定的设计决策

| 主题 | 唯一实施决策 |
|---|---|
| Worker 失效编排 | 新增具体模块 `WorkerSessionInvalidator`，目录不依赖 JobRegistry |
| 失效触发条件 | 只有协议明确返回 `INSTANCE_MISMATCH` 才立即失效 Session |
| 过期清理 | `WorkerDirectory` 物理删除并返回 Session，Invalidator 批量失败对应 Job |
| 快照前置条件 | 快照只接受已注册且 instance 完全匹配的 Worker，禁止由快照隐式注册 |
| Master 重启恢复 | Worker 仅在收到 `NOT_FOUND` 时重新注册并重发当前完整快照 |
| Worker 容量 | 单一 `ExecutionCapacity`，move-only `ExecutionPermit` 负责恰好一次释放 |
| Worker 快照一致性 | 使用互斥锁保护的物化投影 `WorkerSnapshotState`；不使用 C++17 seqlock |
| Worker 生命周期 | 使用 mutex + condition variable 的状态机；不采用“仅约定单线程调用” |
| Standalone TTL 测试 | 共享 `WorkerDirectoryOptions` 和可控单调时钟，不等待真实 45 秒 |
| 版本 | 根目录 `VERSION` 是 DCP 产品版本唯一人工维护来源 |

这些决策是后续实现的约束。若实现中发现无法满足，必须先更新本报告并说明兼容性影响，不能在代码中另行选择第二套机制。

## 4. Phase 1：Master 实例失效即时收敛

### 4.1 协议字段

在 `src/common/Protocol/MasterWorker/worker_execution.proto` 增加：

```proto
enum WorkerFailureReason {
    WORKER_FAILURE_REASON_UNSPECIFIED = 0;
    WORKER_FAILURE_REASON_INSTANCE_MISMATCH = 1;
    WORKER_FAILURE_REASON_CAPACITY_EXHAUSTED = 2;
    WORKER_FAILURE_REASON_REJECTED = 3;
    WORKER_FAILURE_REASON_INTERNAL = 4;
}

message StartTaskResponse {
    OperationStatus status = 1;
    WorkerFailureReason failure_reason = 2;
}

message GetTaskResponse {
    OperationStatus status = 1;
    string job_id = 2;
    JobState state = 3;
    uint32 progress_percent = 4;
    google.protobuf.Struct result = 5;
    string error_message = 6;
    WorkerFailureReason failure_reason = 7;
}

message CalculateTaskResponse {
    OperationStatus status = 1;
    google.protobuf.Struct result = 2;
    WorkerFailureReason failure_reason = 3;
}
```

为避免恢复注册的 TOCTOU，在 `worker_control.proto` 同时增加：

```proto
enum RegisterWorkerDisposition {
    REGISTER_WORKER_DISPOSITION_UNSPECIFIED = 0;
    REGISTER_WORKER_DISPOSITION_ACCEPTED = 1;
    REGISTER_WORKER_DISPOSITION_ENDPOINT_OCCUPIED = 2;
}

// 向现有 RegisterWorkerRequest 追加：
bool only_if_absent = 4;

// 向现有 RegisterWorkerResponse 追加：
RegisterWorkerDisposition disposition = 5;
```

普通首次注册使用 `only_if_absent=false`，保留“新实例替换旧实例”的现有语义；仅快照 NOT_FOUND 恢复使用 `true`。`WorkerDirectory::RegisterWorker` 在目录锁内对恢复注册执行“endpoint 不存在则创建、同 instance 则幂等接受、不同 instance 则返回 occupied 且绝不替换”。所有成功注册都设置 disposition=`ACCEPTED`；条件冲突设置 `ENDPOINT_OCCUPIED` 且返回非零 code。Reporter 收到 `ENDPOINT_OCCUPIED` 后停止上报并进入失败/停机路径。

协议不变量：

- `status.code == OK` 时 `failure_reason` 必须为 `UNSPECIFIED`；
- Worker 能识别的非 OK 原因必须显式填写；
- brpc controller 失败在 Master 本地映射为 `kTransportFailure`；
- 旧 Worker 缺少字段时得到默认 `UNSPECIFIED`，本地映射为 `kUnavailable`，绝不能推断为实例不匹配；
- 本项目内部协议采用协调升级，不承诺 Master/Worker 滚动兼容。

在 `WorkerExecutionPort.h` 定义本地枚举：

```cpp
enum class WorkerCallFailureReason
{
    kNone,
    kInstanceMismatch,
    kCapacityExhausted,
    kWorkerRejected,
    kTransportFailure,
    kUnavailable,
    kInternal,
};
```

三个本地调用结果都增加 `WorkerCallFailureReason failureReason`。映射固定为：协议 `INSTANCE_MISMATCH` → `kInstanceMismatch`、`CAPACITY_EXHAUSTED` → `kCapacityExhausted`、`REJECTED` → `kWorkerRejected`、`INTERNAL` → `kInternal`；controller 失败 → `kTransportFailure`；非 OK 且协议原因为 `UNSPECIFIED` → `kUnavailable`；OK → `kNone`。`WorkerClient`、`StandaloneWorkerExecution` 和测试 Adapter 必须使用同一映射规则。

### 4.2 Session 失效模块

`WorkerDirectory` 只负责目录原子操作：

```cpp
bool WorkerDirectory::InvalidateWorkerSession(
    const WorkerDispatchTarget& expectedTarget);
```

该方法在目录锁内比较 endpoint 和 instance ID；仅当前 Session 仍等于 `expectedTarget` 时删除 WorkerState、route 反向索引和空 route 的轮询游标。它不调用 `JobRegistry`。

新增具体编排模块：

```cpp
class WorkerSessionInvalidator
{
public:
    WorkerSessionInvalidator(WorkerDirectory& directory, JobRegistry& registry);

    void Invalidate(const WorkerDispatchTarget& target,
                    const std::string& errorMessage);
    std::size_t ExpireSessions();
};
```

`Invalidate` 的固定语义：

1. 调用目录的 compare-and-remove；
2. 无论目录是否已被新实例替换，都调用 `FailJobsForWorker` 结束绑定旧 endpoint + instance ID 的非终态 Job；
3. JobRegistry 的终态保护保证重复调用不重复迁移状态；
4. 绝不失败绑定同 endpoint 新 instance ID 的 Job。

`WorkerRouter` 注入 `WorkerSessionInvalidator&`。`Calculate`、`StartTask`、`GetTask` 在且仅在结果为 `kInstanceMismatch` 时调用它。这样同步 `Calculate`（当前绕过 JobManager）也走同一失效路径。

装配顺序调整为：

```text
WorkerDirectory
JobRegistry
WorkerSessionInvalidator
WorkerExecutionPort Adapter
WorkerRouter
JobManager
HTTP / Control Gateway
```

成员声明和析构顺序必须与依赖方向相反，确保所有借用引用在消费者析构前仍有效。

### 4.3 GetTask 竞态

`WorkerRouter::GetTask` 在第二次可用性检查失败时固定返回：

```text
code = UNAVAILABLE
fetched = false
state = UNSPECIFIED
failureReason = kUnavailable
```

不得返回默认构造的 `UNSPECIFIED`，不得换 Worker，不得修改 `acceptedEventRevision`，不得伪造 `fetched=true`。JobManager 收到该结果后立即失败固定绑定的 Job。

### 4.4 Phase 1 测试与验收

至少增加以下行为测试：

```text
CalculateInstanceMismatchInvalidatesSession
StartTaskInstanceMismatchInvalidatesSession
GetTaskInstanceMismatchInvalidatesSession
InstanceMismatchDoesNotDeleteReplacementSession
InstanceMismatchFailsOnlyOldSessionJobs
RepeatedInvalidationKeepsTerminalJobUnchanged
UnspecifiedReasonDoesNotInvalidateSession
TransportFailureDoesNotInvalidateSession
CapacityExhaustedDoesNotInvalidateSession
WorkerBecomesUnavailableBetweenGetTaskChecks
```

验收条件：三个入口使用同一个失效模块；`WorkerDirectory` 不依赖 Job 模块；所有非明确 mismatch 的错误不删除 Session。

## 5. Phase 2：Session 过期、注册握手与维护复杂度

### 5.1 WorkerDirectoryOptions

用配置对象替换单个 TTL 构造参数：

```cpp
using WorkerDirectoryClockNow =
    std::function<std::chrono::steady_clock::time_point()>;

struct WorkerDirectoryOptions
{
    std::chrono::milliseconds snapshotTtl{45000};
    std::chrono::milliseconds firstSnapshotGracePeriod{45000};
    WorkerDirectoryClockNow clockNow = [] {
        return std::chrono::steady_clock::now();
    };
};
```

`WorkerState` 明确保存 `registeredAt`、`lastSnapshotAt` 和 `hasAcceptedSnapshot`。所有 elapsed-time 判断只使用注入的 steady clock。

过期规则：

- 未接受快照：`now - registeredAt > firstSnapshotGracePeriod`；
- 已接受快照：`now - lastSnapshotAt > snapshotTtl`；
- `snapshotTtl == milliseconds::max()` 时整个 Session 不参与过期清理，包括首次快照宽限。

新增：

```cpp
std::vector<WorkerSession> WorkerDirectory::RemoveExpiredWorkers();
```

它在同一目录锁内删除状态、route 索引和轮询游标，并返回被删除 Session；不跨模块调用 JobRegistry。

### 5.2 禁止快照隐式注册

为 `SnapshotApplyStatus` 增加 `kUnregistered` 和 `kInstanceMismatch`。`ApplySnapshot` 只接受已经由 `RegisterWorker` 建立、且 endpoint + instance ID 完全匹配的 Session。删除当前“找不到 endpoint 就由快照创建 WorkerState”的分支。

`ReportWorkerSnapshotResponse` 已含 `master_epoch` 和 `accepted_revision`，无需新增字段。Gateway 对 `kUnregistered` 返回：

```text
status.code = NOT_FOUND
master_epoch = 当前 Master epoch
accepted_revision = 0
```

Gateway 将 `kInstanceMismatch` 映射为 `ALREADY_EXISTS`，表示该 endpoint 已由另一实例占用；普通快照字段非法仍映射为 `INVALID_ARGUMENT`。三者不得依赖错误文本区分。

Worker Snapshot Reporter 必须先按响应状态分流：

- `NOT_FOUND`：表示当前 exact Session 未登记，才允许重新注册；
- `OK` 且 `master_epoch` 变化：只更新本地 epoch；该响应已经证明当前 Session 被接受，不重复注册；
- `ALREADY_EXISTS`：旧实例停止上报并进入失败/停机路径，绝不重新注册；
- `INVALID_ARGUMENT`：记录不可重试的快照构造错误，不重新注册；
- 其他错误：保持当前 Session，进入普通有限退避重试。

`NOT_FOUND` 恢复流程固定为：停止本轮普通退避 → 使用当前 endpoint + instance ID 和 `only_if_absent=true` 重新 `RegisterWorker` → 仅在 disposition 为 `ACCEPTED` 时更新 master epoch → 立即重发刚才捕获的完整快照。重发沿用同一 revision；Master 新 Session 的 accepted revision 为 0。注册与重发均使用有限 RPC deadline，并服从 Reporter 的停止请求。

这保证 Master 重启后能恢复目录，同时已经死亡 Worker 的延迟快照不会把物理删除的 Session 复活。若同 endpoint 已注册为另一 instance，返回实例不匹配，不允许旧 Worker 自动覆盖新 Session。

### 5.3 周期维护

删除 `ReportWorkerSnapshot` 和 `RegisterWorker` 请求路径中的 `SweepUnavailableWorkers()` 全表扫描。

`WorkerSessionInvalidator::ExpireSessions()` 固定执行：

```text
expiredSessions = WorkerDirectory::RemoveExpiredWorkers()
JobRegistry::FailJobsForWorkers(expiredSessions, "绑定 Worker 快照已过期")
```

JobManager 后台线程每个维护周期调用一次 `ExpireSessions()`；没有过期 Session 时只产生 O(W) 的目录扫描，不扫描全部 Job。存在 E 个过期 Session 时，批量 Job 收敛为一次 O(N) 扫描，而不是每个 Worker 快照触发 O(N)。

Register/Unregister 的 replaced/target Session 仍通过 `WorkerSessionInvalidator::Invalidate` 精确收敛，不等待周期任务。

### 5.4 Phase 2 测试与验收

使用虚拟单调时钟，禁止 `sleep(45s)`：

```text
RegisteredWorkerGetsFirstSnapshotGracePeriod
WorkerWithoutSnapshotExpiresAfterGracePeriod
WorkerWithSnapshotUsesSnapshotTtl
StandaloneInfiniteTtlSkipsAllExpiration
ExpiredWorkerRemovesRoutesAndRoundRobinState
DelayedSnapshotCannotResurrectExpiredWorker
MasterRestartCausesReregisterAndSnapshotReplay
ReplacementInstanceRejectsOldSnapshot
ReplacementRegistersBetweenNotFoundAndReregister
SnapshotRequestDoesNotScanJobRegistry
ExpiredSessionsAreFailedInOneRegistryPass
```

验收条件：请求路径不再执行 Job 全表 Sweep；快照不能创建 Session；Master 重启恢复测试不依赖真实时间。

## 6. Phase 3：JobRegistry 有界保留

增加 `JobRegistryOptions`：

```cpp
struct JobRegistryOptions
{
    std::chrono::milliseconds terminalRetention{3600000};
    std::size_t maxTerminalJobs = 10000;
    std::size_t maxResultBytesPerJob = 8 * 1024 * 1024;
    std::size_t maxTotalResultBytes = 256 * 1024 * 1024;
    std::size_t cleanupBatchSize = 256;
    JobRegistryClockNow clockNow = /* steady_clock */;
};
```

以上数值就是首版生产默认值。后续如需调整，必须通过独立容量评审变更。配置键固定为：

```yaml
master:
  worker_directory:
    snapshot_ttl_ms: 45000
    first_snapshot_grace_period_ms: 45000
  job_registry:
    terminal_retention_ms: 3600000
    max_terminal_jobs: 10000
    max_result_bytes_per_job: 8388608
    max_total_result_bytes: 268435456
    cleanup_batch_size: 256
```

这些字段进入 `MasterAppOptions`，由现有 `LoadMasterProcessConfig()` 使用 `YamlReader::Fill()` 读取，并同步更新 `config/dcp.yaml`、配置边界测试及 `docs/reference.md`，不能只成为硬编码常量。

`JobRecord` 增加 `std::optional<steady_clock::time_point> finishedAt`。所有进入 SUCCEEDED/FAILED 的路径在 JobRegistry 同一把锁内首次设置它，包括创建失败 Job、分发失败、事件更新、主动刷新和 Worker Session 失效；终态记录不可再次改变 `finishedAt`。

Registry 在同一锁内维护：

- `m_totalResultBytes`；
- 按 `finishedAt, jobId` 排序的终态索引；
- 终态 Job 数量。

写入 result 前用 `ByteSizeLong()` 取得 `newResultBytes`，并读取当前记录的 `oldResultBytes`。单 Job 限制检查新值，总预算只按 `max(newResultBytes - oldResultBytes, 0)` 申请增量；替换为更小结果时立即扣减差额。写路径在 Registry 锁内调用私有 `ReclaimResultBudgetLocked(requiredAdditionalBytes, excludedJobId)`；它可越过周期清理批次限制，按完成时间淘汰最旧终态记录，直到满足硬字节预算或无候选记录。当前正在写入的 Job 必须排除，非终态 Job 永远不是候选。若仍无法满足单 Job 或总预算，则不保存 result，把当前非终态 Job 转为 FAILED、记录本次 event revision，并写入错误“任务结果超过 Master 存储限制”。

新增公开 `CleanupTerminalJobs()` 和私有锁内 helper。周期调用单次最多删除 `cleanupBatchSize` 条，顺序为：超过保留期 → 超过终态数量 → 超过总字节预算；写路径的同步预算回收不受该批次限制。同一条记录只删除一次并同步扣减字节计数。JobManager 周期维护在 Session 清理后调用公开方法。已淘汰 Job 的查询沿用 NOT_FOUND。

测试至少覆盖：

```text
TerminalTransitionSetsFinishedAtOnce
CleanupExpiresOldestTerminalJobsFirst
CleanupHonorsBatchSize
CleanupNeverEvictsActiveJob
OversizedResultFailsJobWithoutStoringPayload
TotalResultBudgetEvictsOldTerminalJobs
ResultByteAccountingSurvivesRepeatedTerminalEvent
ReplacingResultUsesOnlyByteDelta
EvictedJobReturnsNotFound
```

## 7. Phase 4：Worker 容量与一致性快照

### 7.1 ExecutionCapacity 与 Permit

新增单一容量模块：

```cpp
class ExecutionPermit
{
public:
    ExecutionPermit(ExecutionPermit&&) noexcept;
    ExecutionPermit& operator=(ExecutionPermit&&) noexcept;
    ExecutionPermit(const ExecutionPermit&) = delete;
    ExecutionPermit& operator=(const ExecutionPermit&) = delete;
    ~ExecutionPermit();
};

class ExecutionCapacity
{
public:
    std::optional<ExecutionPermit> TryAcquire();
    LoadSnapshot GetSnapshot() const;
    void SetLoadChangedCallback(LoadChangedCallback callback);
};
```

`ExecutionCapacity` 和每个 Permit 共同持有私有 `std::shared_ptr<ExecutionCapacityState>` control block；State 包含 mutex、condition variable、active/max、closed 标志、在途回调数和回调。Permit 不保存指向 `ExecutionCapacity` 外壳的裸指针。Permit 独占一次容量，析构释放；移动后源对象为空；移动赋值必须先释放目标原有容量再接管源所有权。

释放路径在 State 锁内更新计数；若回调有效，则递增在途回调数并复制回调，解锁执行，随后重新加锁递减并通知。`ExecutionCapacity` 析构在 State 锁内标记 closed、清空回调，然后用谓词等待在途回调数归零，再释放自己的 shared_ptr。因此已经复制的回调也不可能越过外壳析构。禁止从 LoadChangedCallback 内销毁其所属 ExecutionCapacity，以避免自等待；上层 Stop 必须先解除回调并等待完成。

容量计数在 State 锁内修改，回调复制后在锁外调用，禁止容量锁内进入快照或 TaskCoordinator。WorkerApp 正常 Stop 仍必须先清空 Task bindings、释放全部 Permit，再销毁 ExecutionCapacity；共享 State 只是异常生命周期的安全兜底，不替代正常停机顺序。

同步 Calculate 在调用栈持有 Permit。异步任务先检查重复 job ID，再获取 Permit，并在获取后于 TaskCoordinator 锁内二次检查重复 ID；竞态失败时局部 Permit 自动释放。

公开查询类型保持可复制：

```cpp
struct TaskBindingSnapshot { /* 不含 Permit */ };
```

内部 `OwnedTaskBinding` 保存 `std::optional<ExecutionPermit>`。终态迁移在 TaskCoordinator 锁内把 Permit 移到局部 `BindingUpdate`，解锁后销毁 Permit，再发布外部回调。重复终态通知因为内部已无 Permit，不会再次释放。Stop 时在锁内交换整个 binding 容器，锁外析构以释放全部 Permit。

删除 `TaskCoordinator::m_activeTasks` 这类第二份容量权威状态；`ActiveTaskCount` 和快照负载只读取 `ExecutionCapacity`。

### 7.2 WorkerSnapshotState

采用物化不可变投影，不采用全局 generation/seqlock 无锁读协议。原因是 C++17 下普通字段的无锁并发读取会产生数据竞争，原子化全部复杂字段也会显著增加实现风险。下述 per-source generation 只用于拒绝乱序写入，不用于无锁读取。

```cpp
class WorkerSnapshotState
{
public:
    void Initialize(PluginSnapshotData plugins, LoadSnapshot load);
    void UpdatePlugins(PluginSnapshotData plugins);
    void UpdateLoad(LoadSnapshot load);
    WorkerSnapshotData Capture() const;
    void SetChangedCallback(ChangedCallback callback);
};
```

`PluginRegistry` 和 `ExecutionCapacity` 仍是各自业务状态的唯一权威来源。两种来源快照都携带在来源锁内递增并捕获的 `sourceGeneration`。来源释放自身锁后调用 `UpdatePlugins` / `UpdateLoad`；`WorkerSnapshotState` 分别记录已接受的 plugin/load generation，并忽略 generation 小于等于已接受值的迟到更新，防止并发回调让投影倒退。

`WorkerSnapshotState` 在自己的一把 mutex 下比较并替换投影；被接受更新的序列化内容实际变化时 revision 恰好增加一次，随后在锁外通知 Reporter。RPC Server 启动前调用一次 `Initialize`，原子提交当前实时 PluginRegistry 投影（通常为空，不得把持久化元数据当作可执行路由）和初始 load 投影，并把 revision 设为 1；`Initialize` 只能调用一次。初始化完成后才允许插件注册 RPC 到达，避免早到 Update 被 Initialize 覆盖。

插件、算法、模型和 route 作为一次 `PluginSnapshotData` 更新，不得分四次推进 revision。列表在进入 SnapshotState 前按稳定键排序并规范化，避免仅容器遍历顺序不同导致 revision 变化。

`Capture()` 在同一锁下复制 revision 和全部内容。核心不变量为：

```text
同一 revision 永远对应同一序列化内容；
序列化内容变化必定推进 revision；
一次逻辑变化最多推进一次 revision。
```

一次 `Capture()` 返回在 SnapshotState 锁内真实提交过的 `(pluginGeneration, loadGeneration, revision, content)` 组合；允许插件与负载来自不同逻辑时刻，但不允许单个来源内部字段撕裂，也不允许已接受 generation 回退。周期心跳可用相同 revision 重发完全相同的内容，Master 接受 duplicate 并刷新 TTL。

### 7.3 Phase 4 测试与验收

```text
SyncPermitReleasedOnReturnAndFailure
AsyncPermitMovesIntoOwnedBinding
DuplicateJobIdDoesNotAcquireTwice
TerminalAndRepeatedTerminalReleaseExactlyOnce
ShutdownReleasesPermitsOutsideCoordinatorLock
CapacityCallbackRunsOutsideCapacityLock
CapacityDestructionWaitsForInFlightCallback
SameRevisionAlwaysHasSameSerializedSnapshot
LogicalPluginUpdateAdvancesRevisionOnce
LoadAcquireAndReleaseEachAdvanceRevisionOnce
PeriodicHeartbeatReusesRevisionWhenContentUnchanged
LateSourceGenerationCannotRollBackProjection
ConcurrentCaptureReturnsCommittedProjectionPair
PermitReleaseIsSafeAfterCapacityFacadeDestruction
```

并发相关测试至少重复运行 100 次；若构建环境提供 TSan，增加一次 Worker 相关 TSan 运行并记录结果。

## 8. Phase 5：WorkerApp 生命周期事务

### 8.1 状态机契约

固定采用：

```cpp
enum class WorkerAppState
{
    kCreated,
    kStarting,
    kRunning,
    kStopping,
    kStopped,
    kFailed,
};
```

状态由 lifecycle mutex + condition variable 保护，但任何 RPC、回调、Server Join 或 bthread Join 都不得在持有 lifecycle mutex 时执行。

- 同一时刻只有一个线程拥有 Start 或 Stop 的执行权；
- Running 状态再次 Start 返回 true；
- Stopped 或 Failed 状态不允许同一对象重新 Start，调用方需重建 WorkerApp；
- Starting 期间收到 Stop 时设置 `stopRequested` 并等待 Start owner 在阶段边界执行回滚；
- 多个 Stop 调用只有一个执行清理，其余等待进入 Stopped/Failed；
- destructor 只作幂等 Stop 兜底，调用方必须保证析构时不存在并发成员调用。

`RunUntilAskedToQuit()` 不再直接阻塞在 `m_rpcServer->RunUntilAskedToQuit()` 上，也不借用 Server 指针。仅 Running 状态允许一个调用者进入；它在 lifecycle 锁内设置 `runActive=true`，随后通过应用自己的 condition variable 做可唤醒等待，谓词为“状态不再是 Running 或 `brpc::IsAskedToQuit()`”。为感知 brpc 全局信号，可使用有限周期的 `wait_for`，但 Stop 必须立即 notify。退出时清除 `runActive` 并通知。Stop owner 先把状态改为 Stopping 并 notify，使新 Run 调用直接返回、现有 Run 有界退出；Server 的 Stop、Join 和 reset 均由唯一 Stop owner 执行。Run 不访问 Server，因此不存在并发 reset 的悬空引用。

### 8.2 启动阶段

HealthProbe、TaskMonitor 和 Snapshot Reporter 的 Start 均改为返回 `bool`，并由各组件在失败时记录包含组件名和失败阶段的错误。启动顺序固定为：

1. 初始化数据库、回调和 Scheduler Client；
2. 用当前实时 PluginRegistry 状态以及 `activeTasks=0、maxTasks=maxConcurrency` 初始化 WorkerSnapshotState；
3. 创建并 AddService；
4. 启动 RPC Server，得到真实 endpoint；
5. 向 Master 注册；
6. 启动 Snapshot Reporter；
7. 启动 HealthProbe；
8. 启动 TaskMonitor；
9. 提交 revision=1 的初始完整快照通知；
10. 状态进入 Running。

每步完成后更新仅由 Start owner 持有的 `StartProgress`。开始下一阶段前检查 `stopRequested`。

### 8.3 失败回滚与正常停止

新增 `RollbackStart(StartProgress)`，不能通过当前 `m_started` 门禁复用旧 Stop。回滚和正常停止使用同一安全静默顺序：

1. 状态进入 Stopping，禁止新启动；
2. notify 并等待 `runActive=false`；若 Server 已启动，再 Stop + Join，停止接收新执行请求；
3. 停止并 Join TaskMonitor；
4. 停止并 Join HealthProbe；
5. 停止其他快照通知生产者并解除回调；
6. 停止并 Join Reporter，等待在途快照 RPC 结束；
7. 若曾注册，向 Master 精确注销；
8. 销毁 Service、Server 并停止 WorkerComponent 剩余资源；
9. 正常停止进入 Stopped；启动失败进入 Failed；唤醒所有等待者。

SchedulerClient 的 `RegisterWorker`、`UnregisterWorker`、`ReportWorkerSnapshot` 和 `ReportJobEvent` 全部必须配置有限 deadline；Reporter 退避等待和所有内部 condition-variable 等待必须可被 Stop 唤醒。Stop 对 `UnregisterWorker` 采用有界 best-effort：超时后记录 WARN 并继续本地清理，不能无限阻塞唯一 Stop owner。注销完成后不得再产生或发送快照。清理函数对每个未启动阶段均为空操作，且不抛异常。

测试使用可注入的组件启动 Adapter/故障点，不绑定真实端口：

```text
ServerStartFailureLeavesNoResource
RegistrationFailureStopsServer
ReporterStartFailureUnregistersAndStopsServer
HealthProbeStartFailureStopsReporterAndUnregisters
TaskMonitorStartFailureStopsAllEarlierStages
StopDuringStartingRequestsRollback
StopWhileRunUntilAskedToQuitIsBlocked
ConcurrentStopHasSingleJoinAndUnregisterOwner
UnregisterOccursAfterReporterJoin
NoSnapshotIsSentAfterUnregister
FailedAppCannotRestart
```

## 9. 实施前置 Phase 0：格式门禁基线

在语义整改前单独执行并提交以下 8 个文件的格式化，避免逻辑提交混入机械噪声：

```text
src/worker/WorkerComponent.cpp
src/worker/WorkerComponent.h
src/worker/WorkerApp.cpp
src/worker/WorkerApp.h
src/worker/Task/TaskCoordinator.cpp
src/worker/PluginManager/PluginMetadataStore.cpp
src/worker/PluginManager/PluginRegService.cpp
src/worker/PluginManager/PluginRegistry.cpp
```

原报告中的 `src/worker/Plugin/...` 路径错误，已修正为实际的 `PluginManager`。

格式提交只能包含上述机械变化。执行：

```bash
clang-format -i <上述文件>
clang-format --dry-run --Werror <上述文件>
git diff --check
```

## 10. Phase 6：Standalone 装配与版本单源

### 10.1 Standalone 无限 TTL

新增生产函数 `MakeStandaloneWorkerDirectoryOptions()`，由 `StandaloneApp` 和测试共同调用。它只设置 `snapshotTtl = milliseconds::max()`，其余规则复用 `WorkerDirectoryOptions`。测试向返回的 Options 替换 fake clock，构造真实 WorkerDirectory 并推进虚拟时间，验证 Session、route 和轮询状态均不被删除。

该函数是装配策略，不暴露 StandaloneApp 私有成员，也不增加仅有一个生产 Adapter 的抽象接口。

### 10.2 VERSION 单源

根目录 `VERSION` 只表示 DCP 产品版本，不替代插件包版本、模型版本或协议字段。

必须完成：

- `conanfile.py` 通过 `set_version()` 和 `self.recipe_folder/VERSION` 读取；
- `scripts/build/prepare_source_cache.sh` 直接读取 `VERSION`；
- `docker/scripts/build_base_image.sh` 直接读取 `VERSION`；
- `scripts/build/package.sh`、`docker/scripts/package.sh` 保持读取 `VERSION`；
- Docker build ARG 和缓存文件名使用脚本传入的 DCP 版本，不在 Dockerfile 重复硬编码；
- 新增 `scripts/check-version-consistency.sh`，校验 VERSION 非空且匹配 `^[0-9]+\.[0-9]+\.[0-9]+([+-][0-9A-Za-z.-]+)?$`，并验证 Conan、源码缓存和包名解析结果一致；
- CI 和 `run_tests.sh` 的工程检查阶段调用该脚本。

测试修改临时工作副本中的 VERSION，验证所有 DCP 产物命名同步变化；不得修改真实工作区 VERSION。

## 11. 提交顺序与依赖关系

必须按以下顺序拆分，小提交均要求可构建、可测试：

1. `style(worker)`：第 9 节格式基线；
2. `fix(master)`：failure_reason 协议、三入口传播和 SessionInvalidator；
3. `fix(master)`：GetTask 竞态；
4. `fix(worker)`：先实现并测试收到 `NOT_FOUND` 后的重新注册和快照重放；旧 Master 尚不返回该状态，因此行为保持兼容；
5. `fix(master)`：WorkerDirectoryOptions、物理过期清理、禁止快照隐式注册；此时 Worker 已具备恢复能力；
6. `refactor(master)`：移除请求路径全量 Sweep，接入周期 Session 维护；
7. `feat(master)`：JobRegistry 保留策略和字节预算；
8. `refactor(worker)`：ExecutionCapacity、Permit 和 TaskBinding 所有权；
9. `refactor(worker)`：WorkerSnapshotState；
10. `refactor(worker)`：后台 Start 结果、WorkerApp 状态机和启动事务；
11. `test(standalone)`：无限 TTL 装配策略测试；
12. `chore(version)`：VERSION 单源及一致性检查；
13. `docs`：更新 architecture/reference、配置和最终验证记录。

依赖约束：步骤 2 先于 3；步骤 4 必须先于 5，步骤 5 必须先于 6；步骤 8 先于 9；步骤 9 先于 10。不得把格式基线、协议变更、容量重构和生命周期重构合并成一个提交。

## 12. 每个 Phase 的完成定义

每个 Phase 只有同时满足以下条件才可标记完成：

1. 新增本文列出的行为测试，测试名可按本项目命名规范微调，但场景不得缺失；
2. 受影响头文件和源文件通过项目 `.clang-format`；
3. Debug 和 Release 构建无新增警告；
4. 受影响 suite 通过；
5. `git diff --check` 通过；
6. 文档、配置示例、CMake 和脚本与接口变化同步；
7. 提交只包含该 Phase 范围，未顺手修复额外问题。

最终合并门禁必须实际执行：

```bash
git rev-parse HEAD
git status --short
git diff --check

./scripts/build.sh debug
./scripts/run_tests.sh debug

./scripts/build.sh release
./scripts/run_tests.sh release

rg --files scripts .offline-env -g '*.sh' \
    | xargs -n1 bash -n

./scripts/check-version-consistency.sh
```

另外对所有本次触及的 C++ 文件执行 `clang-format --dry-run --Werror`。容量、快照和生命周期并发测试至少重复 100 次；若 TSan 因 brpc 或第三方库不兼容无法运行，必须记录具体阻塞，而不能写成“已通过”。

## 13. 最终判断

历史五项整改真实存在且当前复核通过；本报告列出的剩余问题也真实存在。原整改方向总体合理，但此前版本含职责跨层、候选方案未决、快照复活窗口、move-only Permit 与可复制 TaskBinding 冲突，以及错误格式路径，因此不能直接执行。

本修订版已经把接口、所有权、同步边界、失败顺序、任务依赖和验收门槛固定下来，可直接作为整改实施基线。当前代码状态仍是“待整改”，只有第 12 节门禁全部通过并把实测结果回填后，才能将报告状态改为“整改完成”。
