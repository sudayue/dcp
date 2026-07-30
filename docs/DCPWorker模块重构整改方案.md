# DCP Worker 模块重构整改方案

> ⚠️ **PARTIALLY_MERGED**（P-1 对账 2026-07-30）：本文档识别的 Worker 问题有效，但 WorkerComponent 仍在、Task 未提取，R04/R05/R06 待做。权威实施依据为 v3.1/v2.1，状态见 `docs/refactor/historical-plans.md`。本文保留作问题清单参考。

## 1. 文档定位

本文针对 `src/worker` 当前实现给出可直接执行的整改基线。审查基于 2026-07-26 的 `HEAD dcc41a7`，并结合已经完成一轮重构的 common、master 现状核对协议和调用语义。

本文是 `docs/DCP_最新代码复核审查与整改报告_整改基线版.md` 中 Worker 部分的细化与更新：既有的 `ExecutionCapacity`、`WorkerSnapshotState`、WorkerApp 生命周期状态机决策继续有效；本文补充当前代码已经证实的任务分发竞态、插件失效旁路、事件上报阻塞和终态数据无界保留等问题，并给出唯一实施顺序。

本轮审查只覆盖：

- `src/worker/**`；
- Worker 直接使用的 common 协议与插件运行时接口；
- `test/worker/**` 以及 Standalone 对 WorkerComponent 的复用边界。

本轮不修改 common/master 协议，不改变 Plugin Process 自启动并向 Worker 注册的架构，不恢复“Worker 拉起插件进程”的旧职责，也不以单纯拆文件作为整改目标。

## 2. 当前基线与结论

### 2.1 已执行验证

| 项目 | 结果 |
|---|---|
| `./scripts/run_tests.sh --suite worker` | 7/7 通过，0.97s |
| Worker 既有 8 个基线文件 `clang-format --dry-run --Werror` | 失败 |
| 本轮完整 Debug/Release 构建 | 未执行；本轮只审查并产出方案 |

格式失败涉及 `WorkerComponent.cpp/.h`、`TaskCoordinator.cpp`、`PluginMetadataStore.cpp`、`PluginRegService.cpp`、`PluginRegistry.cpp`。其中 `WorkerComponent.cpp` 第 42 行存在两条语句挤在同一行。格式问题应独立提交，不能混入语义整改。

工作区在本轮开始前已有 `.gitignore`、`AGENTS.md`、`config/PROPOGATION.json` 等用户修改和若干未跟踪文件；它们不属于本文整改产物，后续提交不得顺带纳入。

### 2.2 总体判断

Worker 当前主流程可以运行，现有测试也覆盖了注册幂等、多实例路由、租约 fencing、固定实例任务绑定、SQLite schema 和基本协议错误。但实现尚不能作为稳定整改终点，原因不是类的数量，而是四个跨线程不变量没有单一所有者：

1. 同步与异步执行没有共享同一个容量准入源；
2. 任务“已绑定、正在分发、允许查询、进入终态”的状态边界不完整；
3. 插件实例失效后的路由、Channel、任务和元数据副作用没有统一事务；
4. Worker 生命周期、快照 revision 和上报线程停止顺序没有统一状态机。

整改优先级必须是“先修可产生错误结果的竞态，再收口状态所有权，最后优化性能与结构”。不得先大规模移动目录或重命名类型。

## 3. 当前结构与关键调用链

```text
WorkerApp
├── brpc::Server
│   ├── WorkerExecutionServiceImpl ──> WorkerComponent
│   └── PluginRegService ────────────> PluginRegistry
├── WorkerSchedulerClient ──────────> MasterWorkerControlService
└── WorkerComponent
    ├── PluginRegistry
    ├── PluginMetadataStore
    ├── Channel cache ───────────────> PluginRuntimeService
    ├── HealthProbe bthread
    └── TaskCoordinator
        └── Monitor bthread ─────────> PluginRuntimeService
```

当前主要线程/回调关系如下：

- Master 请求线程调用 WorkerExecutionService，再进入同步 Calculate 或异步 Start/Get；
- Plugin 注册请求线程完成 Handshake 后直接修改 PluginRegistry；
- TaskMonitor 轮询插件状态，并同步回调 WorkerApp 上报 JobEvent；
- HealthProbe 清理租约或探测失败实例，并回调 WorkerApp 触发快照；
- Snapshot Reporter 捕获多个来源的状态并向 Master 上报，必要时执行条件恢复注册；
- Stop 线程负责 Server、Reporter、Monitor、HealthProbe 和 Master 注销，但当前没有唯一状态机所有者。

`TaskCoordinator` 已将选择、启动、查询封装为注入函数，这是可保留的有效 seam。`PluginMetadataStore` 已明确为“最后已知描述”的持久化 Adapter，不应提升为实时路由权威来源。

## 4. 已确认问题清单

### 4.1 P0：可能产生错误结果或错误注册状态

| ID | 问题与代码证据 | 触发条件 | 影响 |
|---|---|---|---|
| W-P0-01 | `TaskCoordinator::StartTask` 先插入 PENDING binding，再同步调用 `StartExecution`；Monitor 会查询所有非终态 binding | Start RPC 较慢且 Monitor 先运行 | Monitor 可收到 NOT_FOUND 并置任务 FAILED，随后 StartTask 却向 Master 返回 OK |
| W-P0-02 | WorkerApp 停机先 Unregister，再停止 Snapshot Reporter | Stop 与快照恢复注册并发 | Reporter 可在注销后重新注册，Stop 返回后 Master 仍残留 Worker |
| W-P0-03 | 同步 Calculate 使用独立原子计数，异步 Start 只检查 `TaskCoordinator::m_activeTasks` | 同步与异步请求并发 | 实际执行数突破 `maxTasks`，快照出现 `activeTasks > maxTasks` 并被 Master 拒绝 |
| W-P0-04 | `PluginRegService::UnregisterPlugin` 直接删除 Registry，绕过 WorkerComponent 驱逐路径 | Plugin 主动注销 | 缓存 Channel 未删除，绑定该实例的任务不能立即收敛 |

### 4.2 P1：生命周期、一致性和资源上界

| ID | 问题与代码证据 | 影响 |
|---|---|---|
| W-P1-01 | WorkerApp 仅用 atomic `m_started` 标记，Server 指针和启动阶段无统一锁；Start 失败不逐步回滚 | 并发 Start/Stop/Run 存在数据竞争或悬空访问，失败对象残留已监听 Server/回调 |
| W-P1-02 | HealthProbe、TaskMonitor、Reporter 的 Start 返回 void，且 started 标志未统一同步 | 子线程启动失败时 WorkerApp 仍可能报告启动成功；并发 Start/Stop 不安全 |
| W-P1-03 | Reporter 等待不使用 `m_reportPending` 谓词；退避采用最长 30s 的不可中断 sleep | 通知丢失、重试额外延迟，Stop join 最坏阻塞约 30s |
| W-P1-04 | 快照 revision、插件、route keys、异步负载和同步负载分别读取 | 同一 revision 可能标记不同逻辑时刻的数据，重试内容也可能变化 |
| W-P1-05 | JobEvent 在 Monitor/请求路径同步调用 Master，失败后只记录日志 | Master 变慢会阻塞任务推进；瞬时失败丢失事件 |
| W-P1-06 | `ApplyQueryResult` 不校验状态转移、进度范围和进度单调性 | Worker 可保存 RUNNING→PENDING 或 progress > 100 的非法状态，随后被 Master 拒绝 |
| W-P1-07 | 终态 TaskBinding 永久保存 payload/result，无 TTL、条数和字节预算 | 长运行 Worker 内存无界增长 |
| W-P1-08 | `StopAll` 不清空/终结 TaskBinding | 同一组件重用时旧任务和容量占用泄漏到下一生命周期 |

### 4.3 P2：可维护性和可扩展性

| ID | 问题与代码证据 | 影响 |
|---|---|---|
| W-P2-01 | 主动驱逐、健康失败、租约过期重复执行 Channel 删除、任务失败、元数据删除和通知 | 新增失效原因时容易遗漏副作用或出现顺序差异 |
| W-P2-02 | `Count()` 包含过期实例，List/Find 过滤过期实例；兼容索引重建仍纳入过期实例 | “实例数量”“可路由集合”“函数/模型索引”语义不一致 |
| W-P2-03 | 注册 Handshake 最多同步重试 10 次，每次 2s，无退避或停止信号 | 单个恶意/故障注册可占用服务线程约 20s |
| W-P2-04 | 每个任务串行查询、每个插件串行健康 RPC | 任务/实例数增加后轮询周期与 Stop 延迟线性增长 |
| W-P2-05 | Channel 初始化在全局缓存锁内执行 | 慢初始化阻塞其他路由的 Channel 查询、创建和删除 |
| W-P2-06 | SchedulerClient 策略硬编码，Init 与并发调用契约未限定；错误映射在多方法重复 | 难以测试 deadline/重试，运行参数不能按部署环境调整 |
| W-P2-07 | ExecutionService 通过精确匹配中文错误文本识别容量耗尽 | 修改错误文案即可破坏结构化 failure_reason |

### 4.4 关键证据锚点

- 任务先入表后分发、Monitor 查询全部非终态任务：`src/worker/Task/TaskCoordinator.cpp:92`、`:121`、`:243`；
- 同步负载独立计数且不参与准入：`src/worker/WorkerComponent.cpp:230`、`:253`、`:280`；
- Plugin 主动注销直接操作 Registry：`src/worker/PluginManager/PluginRegService.cpp:195`；
- 三条插件失效副作用重复：`src/worker/WorkerComponent.cpp:116`、`:135`、`:156`；
- Worker 先注销、后停止 Reporter：`src/worker/WorkerApp.cpp:169`、`:182`、`:195`；
- Reporter 忽略 pending 谓词并使用不可中断 sleep：`src/worker/WorkerApp.cpp:219`、`:229`、`:312`；
- 快照分裂采集：`src/worker/WorkerApp.cpp:235` 至 `:251`；
- 本地状态迁移无合法性校验：`src/worker/Task/TaskCoordinator.cpp:288`；
- 容量失败依赖中文文本：`src/worker/Service/WorkerExecutionServiceImpl.cpp:22`。

## 5. 目标模块、所有权与最终目录

本节分别描述逻辑所有权和物理目录。逻辑图表示对象生命周期与依赖方向，不等同于文件夹层级。

不新增 `WorkerRuntime`。现有 `WorkerComponent` 已经是 Worker 与 Standalone 共用的执行内核；再增加一层 Runtime 外壳只会重复生命周期职责并增加转发。整改后由 WorkerApp 管理进程和控制面生命周期，WorkerComponent 管理可复用执行面生命周期。

### 5.1 逻辑所有权

```text
WorkerApp                             Worker 进程组合根和控制面生命周期 owner
├── WorkerComponent                  Worker/Standalone 共用的执行内核
│   ├── ExecutionCapacity            同步/异步共享准入
│   ├── TaskCoordinator              异步任务绑定与状态机
│   ├── PluginRuntimeDirectory       实时插件实例目录
│   │   ├── PluginRegistry           路由、租约和索引状态
│   │   └── PluginChannelPool        反向 RPC Channel 生命周期
│   ├── PluginMetadataStore          最后已知插件描述缓存
│   └── PluginRegService             Plugin → Worker 协议 Adapter
├── WorkerExecutionServiceImpl       Master → Worker 协议 Adapter
├── brpc::Server                     借用两个 Service，不拥有业务状态
└── 控制面职责分组（不是类）          Worker 进程专用，不进入 Standalone 执行内核
    ├── WorkerSnapshotState          可重放的一致性物化快照
    ├── WorkerSnapshotReporter       快照心跳、退避与恢复注册
    ├── WorkerJobEventDispatcher     有界、非阻塞的 JobEvent 投递
    └── WorkerSchedulerClient        Master RPC Adapter
```

控制面节点只是图中的职责分组，不创建对应的包装类。WorkerApp 直接组合其中四个具体模块。

WorkerComponent 不负责 Master 注册、快照重试或进程退出；WorkerApp 不直接操作 PluginRegistry、ChannelPool 或 TaskBinding。PluginMetadataStore 归属插件子系统，由 WorkerComponent 持有，不能作为 WorkerApp 的独立顶层状态。

### 5.2 最终物理目录

保留当前目录骨架，只增加有实际状态或并发职责的文件，避免为重构而整体搬迁：

```text
src/worker/
├── CMakeLists.txt
├── README.md
├── WorkerMain.cpp
├── WorkerApp.h/.cpp
├── WorkerComponent.h/.cpp
├── Task/
│   ├── ExecutionCapacity.h/.cpp
│   └── TaskCoordinator.h/.cpp
├── PluginManager/
│   ├── PluginKind.h
│   ├── PluginRegistry.h/.cpp
│   ├── PluginChannelPool.h/.cpp
│   ├── PluginRuntimeDirectory.h/.cpp
│   ├── PluginMetadataStore.h/.cpp
│   └── PluginRegService.h/.cpp
├── Runtime/
│   ├── WorkerSchedulerClient.h/.cpp
│   ├── WorkerSnapshotState.h/.cpp
│   ├── WorkerSnapshotReporter.h/.cpp
│   ├── WorkerJobEventDispatcher.h/.cpp
│   └── WorkerRegistrationRecovery.h/.cpp
└── Service/
    └── WorkerExecutionServiceImpl.h/.cpp
```

`WorkerRegistrationRecovery` 在 SnapshotReporter 落地期间可以暂时保留为纯策略函数；当恢复注册状态机完全由 Reporter 覆盖后删除，不能长期保留两套恢复流程。

不新建 `Execution/`、`ControlPlane/` 等只有一层转发价值的目录。若后续 Runtime 文件持续增长，再依据真实依赖拆目录，不把本轮预期增长当作提前分层的理由。

### 5.3 ExecutionCapacity

`ExecutionCapacity` 是 `active/max` 的唯一权威来源。`TryAcquire()` 返回 move-only `ExecutionPermit`；同步 Calculate 在调用栈持有 Permit，异步任务将 Permit 移入内部 binding，终态、拒绝、停止和异常路径都通过析构恰好释放一次。

```cpp
struct LoadSnapshot
{
    std::size_t activeTasks;
    std::size_t maxTasks;
    std::uint64_t sourceGeneration;
};

class ExecutionCapacity
{
public:
    std::optional<ExecutionPermit> TryAcquire();
    LoadSnapshot Capture() const;
    void SetChangedCallback(LoadChangedCallback callback);
    void Close();
};
```

容量回调必须复制后在锁外执行。Permit 不能保存指向 Capacity 外壳的裸指针；使用共享 control block 保证异常析构安全。关闭后不再发放 Permit。

### 5.4 TaskCoordinator

TaskCoordinator 只拥有异步任务绑定与状态迁移，不再拥有第二份容量计数。内部状态至少区分：

```text
kDispatching -> kPending -> kRunning -> kSucceeded/kFailed
       |            |          |
       +------------+----------+-> kFailed
```

规则固定为：

- `kDispatching` 不参与 Monitor 查询；
- `StartExecution == accepted` 后原子提交为 kPending；
- `uncertain` 表示请求可能已到达插件，允许进入 kPending 并只查询原实例；
- `rejected` 直接进入 FAILED 并释放 Permit；
- 同 job ID 并发请求只允许一个分发 owner；其他请求等待该次分发完成或返回明确的“正在分发”，不得提前伪造接受成功；
- 状态只允许 PENDING→PENDING/RUNNING/终态、RUNNING→RUNNING/终态；进度范围为 0..100 且不可下降；
- Stop 交换出全部 binding，在锁外释放 Permit、清理回调；
- 终态记录按 retention、条数和 result 字节预算回收，原始 payload 在分发完成后不再长期保存，可改存请求摘要供幂等比较。

公开查询返回不含 Permit 的 `TaskBindingSnapshot`，内部 `OwnedTaskBinding` 才持有 Permit。

### 5.5 PluginRuntimeDirectory

PluginRuntimeDirectory 是插件实例实时状态的唯一写入口，内部组合 PluginRegistry 与 ChannelPool。PluginRegService 只做协议校验和 Handshake，随后调用目录 Port，不得再直接拿 Registry 裸指针。

```cpp
class PluginRuntimeDirectory
{
public:
    PluginRegistrationResult Register(const PluginRegistrationClaim& claim);
    bool Renew(const std::string& routeKey, const std::string& instanceId, std::chrono::milliseconds ttl);
    PluginRemovalResult Unregister(const std::string& routeKey, const std::string& instanceId);
    PluginRemovalResult Evict(const PluginInstanceSnapshot& instanceSnapshot, PluginRemovalReason reason);
    std::vector<PluginRemovalResult> RemoveExpired();
    std::optional<PluginExecutionTarget> Select(const std::string& routeKey);
    PluginSnapshotData Capture() const;
};
```

目录每次成功移除实例时，在释放内部锁后恰好发布一次 `PluginRemovedEvent`。WorkerComponent 在启动前安装不可为空的事件处理器；该处理器固定执行以下完整失效链：

1. 目录内 compare-and-remove 实时路由；
2. 目录内删除精确 `endpoint + instanceId` Channel；
3. 事件处理器失败绑定该实例的非终态任务；
4. 事件处理器仅在 route_key 已无任何实例时删除持久元数据；
5. WorkerComponent 捕获目录的新 source generation，向外发布一次不可变插件投影；WorkerApp 再用它更新 WorkerSnapshotState。

回调必须在目录锁外执行。运行期不允许移除内部事件处理器；Stop 先停止失效事件生产者，再清空向 WorkerApp 发布投影的外部回调，并等待在途回调结束。这样目录不直接依赖 TaskCoordinator、持久化或控制面模块，同时任何注销/驱逐入口也无法绕过执行面副作用。

Registry 内所有公开视图必须使用同一个“有效实例”定义。推荐在每次写操作内先惰性清除过期实例，并让 Count、索引和 Snapshot 都基于有效集合。不可把 SQLite 行恢复为可执行 Route。

ChannelPool 采用锁外初始化、锁内二次检查插入。失败创建不得污染缓存，移除必须按 `instance_id` 精确匹配。

### 5.6 WorkerSnapshotState 与 Reporter

PluginRuntimeDirectory 和 ExecutionCapacity 各自在来源锁内生成单调 `sourceGeneration`。WorkerSnapshotState 接受两类投影更新，忽略迟到 generation，并在自己的锁内形成不可变快照：

```text
同一 revision 永远对应相同序列化内容；
内容变化恰好推进一次 revision；
周期心跳可用同一 revision 重发同一内容。
```

Reporter 只消费 `Capture()` 的结果，不再临时拼接多个来源。等待使用谓词：`stopping || pending || heartbeatDeadlineReached`。去抖、退避和心跳统一使用可唤醒的 condition variable + steady_clock deadline，禁止不可中断 sleep。

恢复注册仍遵循当前 Master 契约：仅 Snapshot 返回 NOT_FOUND 时使用 `only_if_absent=true` 条件注册，并立即重放同一份快照；ALREADY_EXISTS、INVALID_ARGUMENT 属于永久错误，进入应用失败/停机路径。

### 5.7 WorkerJobEventDispatcher

TaskCoordinator 只把不可变 WorkerTaskEvent 放入有界投递器，绝不在 Monitor 或服务请求线程同步调用 Master。投递器按 job ID 保留最新 revision，较新事件可以合并较旧非终态事件；Master 已按 revision 接受跳号事件，并可通过 GetTask 主动刷新，因此事件投递保持“有界、尽力而为、最终由查询兜底”的明确语义。

投递器必须有：最大待投递 job 数、可中断退避、停止策略和丢弃/合并计数。终态事件优先于非终态事件；Stop 时不要求无限等待 Master 恢复，但必须在 deadline 内完成一次有限 flush 或明确记录未投递数量。

### 5.8 WorkerApp 生命周期

固定使用以下状态机，并由 lifecycle mutex + condition variable 保护：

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

任何 RPC、Server Stop/Join、bthread Join 和外部回调都不得在 lifecycle 锁内执行。同一时刻只有一个 Start/Stop owner。Stopped/Failed 对象不支持重新 Start；需要重建 WorkerApp。

正常启动顺序：

1. 初始化数据库、目录、容量、快照状态和回调；
2. 初始化 SchedulerClient；
3. 创建 Service 并 AddService；
4. 启动 Server 并取得真实 endpoint；
5. 向 Master 注册；
6. 启动 Snapshot Reporter；
7. 启动 JobEventDispatcher；
8. 启动 HealthProbe；
9. 启动 TaskMonitor；
10. 提交初始完整快照，进入 Running。

每个阶段记录 `StartProgress`，失败由同一回滚函数按已完成阶段逆序清理。所有后台 Start 返回显式结果。

正常停止顺序：

1. 状态进入 Stopping，唤醒 Run 等待者并停止 Server 接收新请求；
2. Stop + Join TaskMonitor 和 HealthProbe，不再产生任务/插件变化；
3. 解除生产者回调并关闭 ExecutionCapacity；
4. 有界停止 JobEventDispatcher；
5. Stop + Join Snapshot Reporter，确认后续不再恢复注册或发送快照；
6. 向 Master 执行有 deadline 的 best-effort 精确注销；
7. 清理任务 binding、插件目录、Channel、Service 和 Server；
8. 进入 Stopped 并唤醒等待者。

`RunUntilAskedToQuit` 只等待应用状态，不再借用可被 Stop reset 的 Server 指针。

## 6. 分阶段实施方案

### Phase 0：格式与特征测试基线

目标：隔离机械变化，保留当前可观察行为证据。

修改：

- 只对当前格式门禁失败的 Worker 文件执行 clang-format；
- 补充测试辅助 seam：确定性 barrier、fake clock、可控 Scheduler/Plugin 调用；
- 不在本 Phase 修改产品语义；证明缺陷的测试若当前必然失败，先作为下一 Phase 同提交的测试，不向主分支提交红灯。

验收：

```bash
clang-format --dry-run --Werror <本 Phase 涉及的 Worker 文件>
git diff --check
./scripts/build.sh debug
./scripts/run_tests.sh
```

建议提交：`style(worker): 统一 Worker 模块代码格式`。

### Phase 1：任务分发状态机与结构化错误

目标：先消除“本地失败但向 Master 返回接受成功”的错误结果。

修改：

- 为 binding 增加 dispatching 阶段，Monitor 排除 dispatching；
- 明确定义 accepted/uncertain/rejected 的提交规则；
- 并发重复 job ID 等待分发 owner 完成，或返回明确结构化状态；
- 在 Worker 本地引入 `WorkerExecutionResult/WorkerExecutionFailureReason`，ExecutionService 直接映射类型，删除中文错误文本判断；
- 在 ApplyQueryResult 校验状态转移、进度范围与单调性；非法插件响应累计为实例健康失败，但不得污染本地任务投影。

新增测试：

```text
MonitorDoesNotQueryWhileStartDispatchIsInFlight
AcceptedStartCannotReturnAfterLocalTerminalFailure
ConcurrentDuplicateWaitsForDispatchOutcome
UncertainStartQueriesOnlyOriginalInstance
RejectedStartReleasesAdmissionSlot
RunningStateCannotRegressToPending
ProgressCannotDecreaseOrExceedOneHundred
CapacityFailureUsesTypedReasonWithoutMessageParsing
```

退出条件：用 barrier 连续运行 100 次不再出现竞态；业务错误映射不依赖 message。

建议提交：

1. `fix(worker): 隔离任务分发与监控阶段`
2. `fix(worker): 校验插件任务状态转换`
3. `refactor(worker): 使用类型化执行失败原因`

### Phase 2：插件实例目录与统一失效事务

目标：所有插件注册、注销、租约和健康失效走同一状态所有者。

修改：

- 引入 PluginRuntimeDirectory/ChannelPool；
- PluginRegService 依赖目录 Port，不再直接修改 PluginRegistry；
- 合并主动注销、租约过期、健康失败、查询失败四条失效路径；
- 有效实例过滤同时作用于 Count、稳定描述冲突、函数索引、模型索引和 Snapshot；
- Channel 锁外初始化、锁内二次插入；
- Handshake 尝试次数、单次 deadline 和总预算进入类型化配置，等待可取消。

新增测试：

```text
UnregisterRemovesExactChannelAndFailsBoundTasks
UnregisterDoesNotAffectReplacementInstance
AllRemovalReasonsUseSameSideEffects
ExpiredInstanceIsAbsentFromCountAndIndexes
ExpiredDescriptorDoesNotBlockFreshRegistration
LastInstanceRemovalDeletesMetadataOnce
RemovingOneOfManyInstancesKeepsRouteMetadata
ConcurrentChannelCreationPublishesSingleEntry
HandshakeStopsAtTotalBudget
StopCancelsHandshakeRetryWait
```

退出条件：PluginRegistry 只被 PluginRuntimeDirectory 拥有；任何 RPC Service 均不能直接持有 Registry 指针。

建议提交：

1. `refactor(worker): 收口插件实例目录写入口`
2. `fix(worker): 统一插件失效副作用`
3. `refactor(worker): 隔离插件通道缓存`

### Phase 3：统一执行容量与 TaskBinding 有界保留

目标：同步/异步请求共享严格上限，并清除无界任务数据。

修改：

- 实现 ExecutionCapacity + move-only ExecutionPermit；
- Calculate 在选择/调用插件前获取 Permit，所有返回路径自动释放；
- StartTask 在去重后获取 Permit，二次去重后移入 OwnedTaskBinding；
- 删除 `m_activeTasks` 和 `m_activeSyncCalculations` 两套计数；
- Capacity acquire/release 均产生一次 load generation；
- TaskCoordinator Stop 清空 binding 并释放 Permit；
- 增加 terminalRetention、maxTerminalTasks、maxResultBytesPerTask、maxTotalResultBytes 和 cleanupBatchSize；
- 分发完成后只保留幂等摘要，不长期保存完整 payload。

新增测试：

```text
SyncAndAsyncExecutionsShareOneLimit
SyncPermitReleasesOnSuccessAndEveryFailure
AsyncPermitReleasesExactlyOnceAtTerminal
DuplicateJobDoesNotAcquireSecondPermit
StopReleasesAllPermitsOutsideCoordinatorLock
ActiveNeverExceedsMaxUnderConcurrency
LoadAcquireAndReleaseEachNotifyOnce
TerminalTaskExpiresAfterRetention
TerminalCountAndByteBudgetsAreBounded
ActiveTaskIsNeverEvicted
OversizedResultFailsWithoutRetainingPayload
```

退出条件：代码中只有 ExecutionCapacity 能回答 active/max；任意快照都满足 `activeTasks <= maxTasks`。

建议提交：

1. `refactor(worker): 统一同步异步执行容量`
2. `feat(worker): 限制终态任务保留资源`

### Phase 4：一致性快照与非阻塞控制面上报

目标：使 revision、内容和重试形成可证明的一致语义，并解除执行线程对 Master 的同步依赖。

修改：

- 实现 WorkerSnapshotState 和来源 generation；
- Snapshot Reporter 只重发已捕获的不可变快照；
- 用谓词等待与可中断 deadline 替代裸 wait_for/usleep；
- 将条件恢复注册纳入 Reporter 状态机，重放同一 revision/内容；
- 引入有界 WorkerJobEventDispatcher，TaskCoordinator 回调只入队；
- SchedulerClient 返回统一的本地传输/业务结果，所有方法显式使用有限 deadline。

新增测试：

```text
SameRevisionAlwaysSerializesSameSnapshot
PluginChangeAdvancesRevisionExactlyOnce
PermitAcquireAndReleaseAdvanceLoadRevision
LateSourceGenerationCannotRollbackProjection
PendingNotificationSkipsHeartbeatWait
RetryReusesCapturedSnapshot
ReporterStopInterruptsDebounceAndMaxBackoff
NotFoundReregistersAndReplaysSameSnapshot
NoRecoveryForConflictOrInvalidSnapshot
TaskMonitorNeverBlocksOnMasterEventRpc
EventDispatcherCoalescesByJobAndRevision
EventQueueRemainsBoundedDuringMasterOutage
TerminalEventHasPriorityOverProgressEvent
```

退出条件：执行路径不直接调用 WorkerSchedulerClient；注销前 Reporter 必须已 join。

建议提交：

1. `refactor(worker): 引入一致性快照状态`
2. `refactor(worker): 重构可中断快照上报器`
3. `refactor(worker): 异步投递任务状态事件`

### Phase 5：WorkerApp 启停事务

目标：让启动、失败回滚、运行等待和停止拥有唯一状态机与严格顺序。

修改：

- 实现 WorkerAppState、StartProgress 和唯一 Start/Stop owner；
- HealthProbe、TaskMonitor、SnapshotReporter、EventDispatcher 的 Start 均返回结果；
- 实现逐阶段 RollbackStart；
- Run 只等待应用状态，不访问 Server 指针；
- 按第 5.8 节顺序停止，确保 Reporter join 后才 Unregister；
- 清空所有回调并等待在途回调结束，再销毁依赖对象；
- Stopped/Failed 对象拒绝重新 Start，移除隐含的半重用语义。

新增测试：

```text
ServerStartFailureLeavesNoResource
RegistrationFailureStopsServer
ReporterStartFailureUnregistersAndStopsServer
HealthProbeStartFailureRollsBackEarlierStages
TaskMonitorStartFailureRollsBackEarlierStages
StopDuringStartingRequestsRollback
StopWhileRunIsBlockedWakesPromptly
ConcurrentStopHasSingleJoinAndUnregisterOwner
UnregisterOccursAfterAllReportersJoin
NoSnapshotCanReregisterAfterUnregister
FailedOrStoppedAppCannotRestart
DestructorAfterPartialStartIsSafe
```

退出条件：故障注入覆盖每一个启动阶段；Stop 的本地完成时间有明确上界；TSan 可用时 Worker 生命周期用例无数据竞争。

建议提交：`refactor(worker): 建立 WorkerApp 启停事务状态机`。

### Phase 6：轮询伸缩性、配置与文档收尾

目标：在正确性边界稳定后处理线性阻塞和配置漂移。

修改：

- TaskMonitor 按插件实例分组并限制每轮查询预算；先采用固定大小并发窗口，不创建无界 bthread；
- HealthProbe 使用同样的有限并发执行器与单调 deadline；
- SchedulerClient、Plugin RPC、Handshake、Reporter 的 timeout/retry/backoff/queue 上限进入 Worker Options 和 YAML；
- 更新 `src/worker/README.md`、Runtime/Service README、`docs/architecture.md`、`docs/reference.md` 和配置示例；
- 更新 CMake 与脚本，使新增源文件和 Worker suite 保持同步；
- 删除过期注释，例如 WorkerApp.cpp 中“解压 ZIP 插件包”的旧启动描述。

新增测试：

```text
TaskPollingNeverExceedsConfiguredConcurrency
HealthProbeNeverExceedsConfiguredConcurrency
StopWaitsOnlyForBoundedInFlightRpc
WorkerConfigLoadsControlPlaneAndPluginTimeouts
WorkerConfigRejectsInvalidRetryAndQueueLimits
```

退出条件：任务数/插件数增加不会创建无界线程；所有网络等待都有配置上限和停止语义；文档与默认配置一致。

建议提交：

1. `refactor(worker): 限制后台探测并发与等待`
2. `chore(worker): 配置 Worker 运行时策略`
3. `docs(worker): 更新 Worker 架构与运维说明`

## 7. 每个 Phase 的统一完成定义

每个 Phase 必须同时满足：

1. 先增加能证明该 Phase 不变量的测试，测试不得依赖长时间真实 sleep；
2. 受影响 C++ 文件执行 clang-format，并通过 dry-run 门禁；
3. 执行 `./scripts/build.sh debug`，无新增编译警告；
4. 执行相关 Worker 测试，再执行 `./scripts/run_tests.sh` 全量测试；
5. 修改 CMake 或目录结构时同步检查 `scripts/build.sh`、`scripts/run_tests.sh`；
6. 执行 `git diff --check`；
7. 记录当时 HEAD、`git status --short`、实际命令和结果；
8. 不修改当前 Phase 之外发现的额外问题。

每个 Phase 完成后的标准命令：

```bash
clang-format -i <本 Phase 修改的 C++ 文件>
clang-format --dry-run --Werror <本 Phase 修改的 C++ 文件>
./scripts/build.sh debug
./scripts/run_tests.sh --suite worker
./scripts/run_tests.sh
git diff --check
```

最终合并前额外执行：

```bash
./scripts/build.sh release
./scripts/run_tests.sh
./scripts/build/package.sh distributed release
./scripts/build/package.sh standalone release
```

若项目构建已提供 TSan 配置，最终执行 Worker 并发测试；若未提供，不得临时把 TSan 基础设施混入功能提交，应单独记录后续工程项。

## 8. 提交边界与批准要求

推荐提交顺序与 Phase 保持一致，不合并格式、协议/错误模型、容量、快照和生命周期重构。每个提交都必须可构建、可测试、可独立回退。

提交前固定执行：

```bash
git status --short
git diff --name-only --diff-filter=ACMR
git diff --name-only --diff-filter=D
git diff --check
git diff --cached --stat
git diff --cached --check
```

`git add` 只能列出该提交的显式文件，禁止 `git add .`。任何 `git commit` 都必须先向用户展示拟提交文件、验证结果和 commit message，并获得针对该次提交的明确批准；历史批准不得自动沿用到下一次提交。

## 9. 明确不做的事项

- 不让 Worker 直接依赖 `dcp_master_core`；
- 不在 Worker 内拉起或托管 Plugin Process；
- 不把 SQLite 元数据用于恢复实时租约或路由；
- 不以异常作为 RPC 业务错误通道；
- 不用 detach bthread 规避 join 和生命周期设计；
- 不用更长 sleep 掩盖并发测试不稳定；
- 不在一个提交中同时迁移目录、改协议、改容量和改生命周期；
- 不顺手整改审查中发现但不属于当前 Phase 的问题。

## 10. 完成后的核心验收不变量

整改完成后必须能通过测试和代码结构直接证明：

```text
0 <= activeTasks <= maxTasks
一个执行请求最多持有一个 Permit，且最终恰好释放一次
Dispatching 任务不会被 Monitor 查询
任务状态与进度不会回退，终态不可变
同一插件实例的所有失效原因执行同一组副作用
同一 snapshot revision 永远对应同一内容
执行/监控线程不因 Master 上报而阻塞
Reporter 结束后才允许 Unregister，之后不能再次恢复注册
Start 任一阶段失败都会回滚已完成阶段
Stop 与析构后不存在可访问 WorkerApp 成员的后台线程或回调
实时路由、终态任务、事件队列和结果数据均有明确上界
```

达到这些条件后，WorkerComponent 才从“集中转发大量职责的浅聚合”收敛为稳定的执行面门面；后续新增插件类型、调度策略或上报字段时，修改范围才能被限制在对应的深模块内部。
