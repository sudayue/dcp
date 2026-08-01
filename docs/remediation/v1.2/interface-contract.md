# DCP V1.2 数据结构与接口合同

> **性质**：不可由执行 Agent 自行修改的实现合同
> **适用基线**：Git `0c750a0a8df9c8c832294c0e595e83dd1dfc5085`，tree `ddc4a5a06521683ea6715e32ff89d2e35568d73d`
> **原则**：接口可按 C++ 编译细节补充 `const/noexcept/include`，但不得改变职责、字段语义、状态机或调用方向。合同明确标注的 F07→F08 与 F11 生效点除外；这些阶段迁移不得提前、延后或形成双轨。

---

# 1. 跨进程与进程内类型原则

```text
跨进程：
    只使用 Proto

Master 进程内：
    master/Job/JobTypes.h
    master/Worker/WorkerTypes.h

Worker 进程内：
    worker/Plugin/PluginTypes.h
    worker/Task/TaskTypes.h

Plugin Process 内：
    plugins/Core/PluginTypes.h
```

禁止建立 `common/WorkerSnapshot.h`、`common/TaskTypes.h`、`common/PluginRuntimeView.h`。

---

# 2. Master Worker 类型

文件：

```text
src/master/Worker/WorkerTypes.h
```

固定类型：

```cpp
namespace dcp::master {

enum class PluginKind
{
    kModel,
    kHost,
};

enum class WorkerState
{
    kOnline,
    kOffline,
};

struct WorkerSession
{
    std::string endpoint;
    std::string instanceId;

    bool operator==(const WorkerSession&) const = default;
};

struct WorkerRegistration
{
    WorkerSession session;
};

struct PluginView
{
    std::int64_t pluginId = 0;
    PluginKind kind = PluginKind::kModel;
    std::string instanceId;
    std::string rpcEndpoint;
    std::int64_t processId = 0;
    std::string contractDigest;
    std::string modelInfoJson;
    std::vector<std::string> capabilities;
};

struct WorkerSnapshot
{
    WorkerSession session;
    std::uint64_t revision = 0;
    std::uint32_t activeTasks = 0;
    std::uint32_t maxTasks = 0;
    std::vector<PluginView> plugins;
};

struct WorkerView
{
    WorkerSession session;
    WorkerState state = WorkerState::kOnline;
    std::uint64_t revision = 0;
    std::uint32_t activeTasks = 0;
    std::uint32_t maxTasks = 0;
    std::vector<PluginView> plugins;
};

enum class WorkerSelectStatus
{
    kReady,
    kRouteNotFound,
    kCapacityExhausted,
};

struct WorkerSelectResult
{
    WorkerSelectStatus status = WorkerSelectStatus::kRouteNotFound;
    std::optional<WorkerSession> worker;
};

enum class WorkerCallError
{
    kNone,
    kInvalidArgument,
    kUnavailable,
    kInstanceMismatch,
    kCapacityExhausted,
    kTimeout,
    kIndeterminate,
    kInternal,
};

struct CalculateCommand
{
    std::string routeKey;
    std::string payloadJson;
};

struct CalculateResult
{
    WorkerCallError error = WorkerCallError::kInternal;
    std::string resultJson;
    std::string message;
};

struct StartTaskCommand
{
    std::string jobId;
    std::string routeKey;
    std::string payloadJson;
};

struct StartTaskResult
{
    WorkerCallError error = WorkerCallError::kInternal;
    std::string message;
};

struct QueryTaskCommand
{
    std::string jobId;
};

enum class TaskState
{
    kPending,
    kRunning,
    kSucceeded,
    kFailed,
};

struct QueryTaskResult
{
    WorkerCallError error = WorkerCallError::kInternal;
    TaskState state = TaskState::kPending;
    std::uint32_t progressPercent = 0;
    std::string resultJson;
    std::string errorMessage;
    std::string message;
};

std::string MakeRouteKey(PluginKind kind, std::int64_t pluginId);
std::vector<std::string> RoutesOf(const PluginView& plugin);

}  // namespace dcp::master
```

`kIndeterminate` 只用于有副作用的 `StartTask`：RPC 超时或传输失败后，Master 无法证明 Worker 未接收请求。它不得被映射为 Job 的确定失败；`Calculate` 和 `Query` 继续使用具体错误，不返回该值。

固定规则：

```text
Model route_key = "model/" + plugin_id
Host route_key  = "host/" + plugin_id

plugin_id <= 0：
    视为非法，不生成 route_key

Model：
    capabilities 只能包含 descriptor.model.algorithm

Host：
    capabilities 来自 descriptor.host.capabilities
    trim、去空、排序、去重
```

禁止再次增加：

```text
WorkerDispatchTarget
WorkerSession.h
WorkerPluginSnapshot
WorkerRouteSelectionResult
```

---

# 3. Master WorkerService

文件：

```text
src/master/Worker/WorkerService.h/.cpp
```

公开接口按阶段固定。

F07 在 RuntimeDb 尚未存在时使用：

```cpp
WorkerService(
    WorkerServiceOptions options,
    JobRegistry& jobs);
```

F08 引入 RuntimeDb 后，F07 构造函数被替换，F08–F12 的最终接口为：

```cpp
namespace dcp::master {

struct WorkerServiceOptions
{
    std::chrono::milliseconds snapshotTtl{45000};
    std::chrono::milliseconds firstSnapshotGrace{45000};
    std::chrono::milliseconds expireCheckInterval{5000};
};

enum class RegisterWorkerStatus
{
    kAccepted,
    kEndpointOccupied,
    kInvalid,
};

struct RegisterWorkerResult
{
    RegisterWorkerStatus status = RegisterWorkerStatus::kInvalid;
    std::optional<WorkerSession> replacedSession;
    std::string message;
};

enum class ApplySnapshotStatus
{
    kApplied,
    kDuplicate,
    kStale,
    kConflict,
    kUnregistered,
    kInstanceMismatch,
    kInvalid,
};

struct ApplySnapshotResult
{
    ApplySnapshotStatus status = ApplySnapshotStatus::kInvalid;
    std::string message;
};

class WorkerService
{
public:
    WorkerService(
        WorkerServiceOptions options,
        JobRegistry& jobs,
        RuntimeDb& runtimeDb);
    ~WorkerService();

    bool Start();
    void Stop();

    RegisterWorkerResult Register(
        const WorkerRegistration& registration,
        bool onlyIfAbsent);

    bool Unregister(const WorkerSession& session);

    ApplySnapshotResult ApplySnapshot(
        const WorkerSnapshot& snapshot);

    WorkerSelectResult Select(std::string_view routeKey);

    bool IsAvailable(const WorkerSession& session) const;

    std::optional<WorkerView> Find(
        const WorkerSession& session) const;

    std::vector<WorkerView> List() const;
};

}  // namespace dcp::master
```

禁止同时保留两个构造函数。该替换是唯一允许的阶段性接口变化，白名单已经在 F08 开放 `WorkerService.h/.cpp` 与组合根。

内部唯一状态表：

```cpp
struct WorkerEntry
{
    WorkerSession session;
    std::uint64_t revision = 0;
    std::uint32_t activeTasks = 0;
    std::uint32_t maxTasks = 0;
    std::vector<PluginView> plugins;
    TimePoint registeredAt;
    TimePoint lastSnapshotAt;
    bool hasSnapshot = false;
};
```

内部索引：

```text
endpoint → WorkerEntry
route_key → endpoint 集合
route_key → round-robin cursor
```

固定不变量：

```text
1. endpoint 同一时刻只有一个当前 WorkerSession。
2. 新 instanceId 替换旧会话时，旧快照和旧 route 索引原子删除。
3. 同 revision 且内容相同为 Duplicate。
4. 同 revision 但内容不同为 Conflict。
5. 小于当前 revision 为 Stale。
6. Snapshot 必须是完整替换，不允许增量合并。
7. Worker 失效后，绑定该精确 WorkerSession 的未终态 Job 失败。
8. RuntimeDb 写失败不回滚内存状态。
9. Select 只选择 ONLINE、快照新鲜、支持 route 且 activeTasks < maxTasks 的 Worker。
10. 最终选择按最小负载比，负载相同按稳定 round-robin。
```

`WorkerService` 不进行 Worker RPC，不读取 RuntimeDb，不解析 Proto。

---

# 4. WorkerTaskClient

文件：

```text
src/master/Worker/WorkerTaskClient.h/.cpp
```

它是具体类，不是接口。

```cpp
namespace dcp::master {

struct WorkerTaskClientOptions
{
    int connectTimeoutMs = 1000;
    int requestTimeoutMs = 30000;
    int queryTimeoutMs = 1000;
};

class WorkerTaskClient
{
public:
    explicit WorkerTaskClient(WorkerTaskClientOptions options);

    CalculateResult Calculate(
        const WorkerSession& worker,
        const CalculateCommand& command);

    StartTaskResult Start(
        const WorkerSession& worker,
        const StartTaskCommand& command);

    QueryTaskResult Query(
        const WorkerSession& worker,
        const QueryTaskCommand& command);

private:
    brpc::Channel& GetChannel(std::string_view endpoint);

    WorkerTaskClientOptions options_;
    std::mutex channelMutex_;
    std::unordered_map<
        std::string,
        std::unique_ptr<brpc::Channel>> channels_;
};

}  // namespace dcp::master
```

固定职责：

```text
内部类型 ↔ WorkerExecution Proto
brpc Channel 创建和缓存
RPC deadline
错误映射
instance mismatch 映射
Start timeout/transport unknown → kIndeterminate
```

禁止增加：

```text
WorkerExecutionPort
RpcWorkerTaskClient
LocalWorkerTaskClient
WorkerChannelPool
WorkerExecutor
```

Standalone 也使用本类，通过 localhost RPC。

---

# 5. Master Job 类型与接口

文件：

```text
src/master/Job/JobTypes.h
src/master/Job/JobRegistry.h/.cpp
src/master/Job/JobService.h/.cpp
```

固定类型：

```cpp
namespace dcp::master {

enum class JobState
{
    kPending,
    kRunning,
    kSucceeded,
    kFailed,
};

struct JobRecord
{
    std::string jobId;
    std::string routeKey;
    WorkerSession worker;
    JobState state = JobState::kPending;
    std::uint32_t progressPercent = 0;
    std::string resultJson;
    std::string errorMessage;
    std::uint64_t acceptedRevision = 0;
};

struct WorkerJobEvent
{
    WorkerSession worker;
    std::string jobId;
    std::uint64_t revision = 0;
    JobState state = JobState::kPending;
    std::uint32_t progressPercent = 0;
    std::string resultJson;
    std::string errorMessage;
};

}  // namespace dcp::master
```

`JobRegistry`：

```cpp
class JobRegistry
{
public:
    bool Create(JobRecord job);
    bool MarkRunning(
        std::string_view jobId,
        const WorkerSession& worker);
    bool Apply(const WorkerJobEvent& event);
    bool Fail(
        std::string_view jobId,
        std::string message);
    std::size_t FailForWorker(
        const WorkerSession& worker,
        std::string message);
    std::optional<JobRecord> Find(
        std::string_view jobId) const;
};
```

`JobService`：

```cpp
struct JobServiceOptions
{
    std::size_t maxPendingDispatches = 1024;
    std::chrono::milliseconds initialRetryBackoff{100};
    std::chrono::milliseconds maxRetryBackoff{5000};
};

class JobService
{
public:
    JobService(
        JobServiceOptions options,
        JobRegistry& jobs,
        WorkerService& workers,
        WorkerTaskClient& workerClient);
    ~JobService();

    bool Start();
    void Stop();

    CalculateJobResult Calculate(
        const CalculateJobCommand& command);

    StartJobResult Start(
        const StartJobCommand& command);

    QueryJobResult Query(
        std::string_view jobId) const;
};
```

异步 Start 的固定语义：

```text
1. 创建并绑定 Job 后，在首次 Worker RPC 前预留对账队列槽位。
2. 队列已满时不得发送 RPC；返回确定的本地失败。
3. Worker 明确接受后移除对账项并 MarkRunning。
4. Worker 明确拒绝后移除对账项并将 Job 置为 FAILED。
5. timeout/transport unknown 返回 kIndeterminate，Job 保持未终态，对账项保留。
6. 对账线程只向同一 WorkerSession 使用同一 jobId 幂等重试，不得重新选 Worker。
7. 重试采用有上限的退避；同一 Job 同时最多一个在途 Start。
8. JobEvent 到达、WorkerSession 失效或 Job 已终态时移除对账项。
9. Stop 拒绝新任务、唤醒并 join 对账线程，不在锁内执行 RPC 或 callback。
```

不得把 `kIndeterminate` 直接转换为 FAILED，也不得通过换 Worker 重试同一 Job。

禁止：

```text
IJobStore
InMemoryJobStore
JobRepository
JobManager
```

---

# 6. Worker Plugin 类型

文件：

```text
src/worker/Plugin/PluginTypes.h
```

固定类型：

```cpp
namespace dcp::worker {

enum class PluginKind
{
    kModel,
    kHost,
};

struct PluginDescriptor
{
    std::int64_t pluginId = 0;
    PluginKind kind = PluginKind::kModel;
    std::string contractDigest;
    std::string modelInfoJson;
    std::vector<std::string> capabilities;
};

struct RegisterPluginCommand
{
    PluginDescriptor descriptor;
    std::string instanceId;
    std::string rpcEndpoint;
    std::int64_t processId = 0;
    std::uint32_t protocolVersion = 0;
};

struct PluginInstance
{
    PluginDescriptor descriptor;
    std::string instanceId;
    std::string rpcEndpoint;
    std::int64_t processId = 0;
    std::uint32_t protocolVersion = 0;
    TimePoint leaseDeadline;
    std::uint32_t healthFailures = 0;
};

struct PluginTarget
{
    std::string instanceId;
    std::string rpcEndpoint;
};

struct PluginLeaseToken
{
    std::string instanceId;
    std::string rpcEndpoint;
    TimePoint leaseDeadline;
};

enum class PluginRemovalReason
{
    kExplicitUnregister,
    kLeaseExpired,
    kHealthCheckFailed,
    kExecutionQueryFailed,
    kWorkerStopping,
};

struct PluginRemoved
{
    PluginInstance instance;
    PluginRemovalReason reason;
};

struct PluginProjection
{
    std::uint64_t generation = 0;
    std::vector<PluginInstance> plugins;
};

}  // namespace dcp::worker
```

禁止保存可推导字段：

```text
port
routeKey
pluginVersion
workerEndpoint
status
```

---

# 7. PluginDirectory

文件：

```text
src/worker/Plugin/PluginDirectory.h/.cpp
```

接口：

```cpp
class PluginDirectory
{
public:
    explicit PluginDirectory(PluginDirectoryOptions options);

    RegisterResult Register(const RegisterPluginCommand& command);
    bool Renew(std::string_view instanceId);
    std::optional<PluginRemoved> Unregister(
        std::string_view instanceId,
        PluginRemovalReason reason);

    std::optional<PluginRemoved> Evict(
        const PluginLeaseToken& expected,
        PluginRemovalReason reason);

    bool RecordHealthSuccess(const PluginLeaseToken& expected);
    std::optional<PluginRemoved> RecordHealthFailure(
        const PluginLeaseToken& expected,
        std::uint32_t threshold);

    std::optional<PluginTarget> Select(std::string_view routeKey);
    std::optional<PluginInstance> Find(
        std::string_view instanceId) const;

    std::vector<PluginLeaseToken> HealthTargets() const;
    PluginProjection Capture();
    std::vector<PluginRemoved> Clear(
        PluginRemovalReason reason);
};
```

内部索引：

```text
instance_id → PluginInstance
rpc_endpoint → instance_id
route_key → instance_id 集合
route_key → round-robin cursor
```

固定不变量：

```text
instance_id 唯一
rpc_endpoint 唯一
同 instance + 同声明重复注册幂等
同 instance + 不同声明冲突
同 plugin_id 的 contractDigest 必须一致
Renew/Unregister 只按 instance_id
条件驱逐必须匹配 instance_id、endpoint、leaseDeadline
Directory 不执行 callback
Directory 不调用 RPC
```

---

# 8. PluginService 与 PluginClient

`PluginClient`：

```cpp
class PluginClient
{
public:
    explicit PluginClient(PluginClientOptions options);

    HandshakeResult Handshake(
        const RegisterPluginCommand& command);

    PluginCalculationResult Calculate(
        const PluginTarget& target,
        std::string_view payloadJson);

    PluginStartResult Start(
        const PluginTarget& target,
        std::string_view executionId,
        std::string_view payloadJson);

    PluginQueryResult Query(
        const PluginTarget& target,
        std::string_view executionId);

    bool Healthy(const PluginLeaseToken& target);
};
```

`PluginService`：

```cpp
enum class PluginServiceState
{
    kCreated,
    kRunning,
    kStopping,
    kStopped,
};

class PluginService
{
public:
    PluginService(
        PluginServiceOptions options,
        PluginDirectory& directory,
        PluginClient& client);
    ~PluginService();

    bool Start();
    void Stop();

    RegisterResult Register(
        const RegisterPluginCommand& command);
    bool Renew(std::string_view instanceId);
    bool Unregister(std::string_view instanceId);

    PluginCalculationResult Calculate(
        std::string_view routeKey,
        std::string_view payloadJson);

    PluginStartResult StartExecution(
        const PluginTarget& target,
        std::string_view executionId,
        std::string_view payloadJson);

    PluginQueryResult GetExecution(
        const PluginTarget& target,
        std::string_view executionId);

    std::optional<PluginTarget> Select(
        std::string_view routeKey);

    PluginProjection CaptureProjection();
};
```

健康探测线程是 `PluginService.cpp` 私有实现，不建立 `PluginHealthMonitor` 文件。

注册顺序固定：

```text
RPC 字段校验
PluginClient.Handshake
PluginDirectory.Register
```

Handshake 失败不得写 Directory。

---

# 9. PluginRegistrationRpc

文件：

```text
src/worker/Plugin/PluginRegistrationRpc.h/.cpp
```

只负责：

```text
Proto 非空和基础格式校验
endpoint allowlist
Proto → RegisterPluginCommand
调用 PluginService
结果 → Proto
```

业务不变量只在 PluginDirectory。

禁止保留：

```text
PluginRegistrationService
PluginRegistrationValidator
PluginRegistrationPort
RegistrationOptions 独立文件
```

---

# 10. Worker Task 类型与 TaskService

文件：

```text
src/worker/Task/TaskTypes.h
src/worker/Task/TaskService.h/.cpp
src/worker/Task/TaskRpc.h/.cpp
```

核心类型：

```cpp
namespace dcp::worker {

enum class TaskState
{
    kPending,
    kDispatching,
    kRunning,
    kSucceeded,
    kFailed,
};

struct CalculateTaskCommand
{
    std::string routeKey;
    std::string payloadJson;
};

struct StartTaskCommand
{
    std::string jobId;
    std::string routeKey;
    std::string payloadJson;
};

struct QueryTaskCommand
{
    std::string jobId;
};

struct TaskEvent
{
    std::string jobId;
    std::uint64_t revision = 0;
    TaskState state = TaskState::kPending;
    std::uint32_t progressPercent = 0;
    std::string resultJson;
    std::string errorMessage;
};

struct TaskLoad
{
    std::uint32_t activeTasks = 0;
    std::uint32_t maxTasks = 0;
};

using TaskEventHandler = std::function<void(const TaskEvent&)>;

}  // namespace dcp::worker
```

公开接口：

```cpp
class TaskService
{
public:
    TaskService(
        TaskServiceOptions options,
        PluginService& plugins,
        TaskEventHandler eventHandler);
    ~TaskService();

    bool Start();
    void Stop();

    CalculateTaskResult Calculate(
        const CalculateTaskCommand& command);

    StartTaskResult Start(
        const StartTaskCommand& command);

    QueryTaskResult Query(
        const QueryTaskCommand& command);

    TaskLoad CurrentLoad() const;
};
```

`TaskService.cpp` 私有实现允许：

```text
Permit
Reservation
Binding
PollThread
```

但不得新增公开头文件。

固定语义：

```text
1. 同步与异步共享 Worker Task maxConcurrency。
2. Permit 必须 RAII。
3. 同 jobId 的并发或后续顺序 Start 只允许第一个调用真正执行 Select 和 StartExecution。
4. 并发重复调用等待 Reservation 首次 Start 结果；顺序重复调用从 Reservation、Binding 或终态记录回放同一
   StartTaskResult，不得再次分发。
5. jobId 相同但 routeKey 或 payloadJson 不同属于确定的 kInvalidArgument 冲突，不得覆盖原命令或再次分发。
6. 首次 Start 结果、命令指纹和任务记录至少保留到 TaskService.Stop；即使任务已终态也不得提前删除幂等记录。
7. Select 抛异常必须 FailReservation。
8. StartExecution 抛异常必须释放 Permit并发布 FAILED。
9. Query 抛异常按 unavailable 计数，不终止轮询线程。
10. 每个状态变化 revision 单调增加。
11. Stop 拒绝新请求。
12. Stop 把所有未终态任务变成 FAILED：
    errorMessage = "Worker stopping"
13. 每个未终态任务恰好发布一个停止终态事件。
14. eventHandler 抛异常只记录日志，不反向改变任务状态。
```

上述幂等记录是 Master 对 `kIndeterminate` 结果使用同一 WorkerSession、同一 jobId 对账的 Worker 侧闭环。
RPC 响应丢失后再次调用 Start 必须只回放首次结果；任务当前状态只能通过 Query 或 TaskEvent 获得。

`TaskRpc` 是生成 Proto Service 的唯一实现，包含 Ready Gate；`TaskService` 不依赖 Proto。

---

# 11. MasterSession

文件：

```text
src/worker/Master/MasterSession.h/.cpp
```

接口：

```cpp
class MasterSession
{
public:
    explicit MasterSession(MasterSessionOptions options);
    ~MasterSession();

    bool Start(
        PluginService& plugins,
        TaskService& tasks);

    void Publish(const TaskEvent& event);

    void Stop();

    const std::string& InstanceId() const noexcept;
};
```

构造和依赖顺序：

```text
1. WorkerApp 先构造 MasterSession。
2. TaskService 的事件回调固定绑定 MasterSession::Publish。
3. PluginService 和 TaskService 构造完成后，
   WorkerApp 调用 MasterSession::Start(plugins, tasks)。
```

内部私有状态：

```text
Worker instance_id
Master brpc Channel
Master epoch
Snapshot revision
Snapshot thread
JobEvent queue
JobEvent thread
Stop flag
```

固定语义：

```text
Start：
    建立 Channel
    向 Master RegisterWorker
    启动 JobEvent thread
    启动 Snapshot thread

Publish：
    只入队，不在 TaskService 调用线程同步执行 RPC

Snapshot：
    每次从 PluginService.CaptureProjection 与 TaskService.CurrentLoad
    生成完整快照

Stop：
    停止 Snapshot
    flush JobEvent 到配置 deadline
    UnregisterWorker
    停止 Event thread
```

禁止拆出：

```text
MasterControlClient
SnapshotReporter
SnapshotState
JobEventDispatcher
RegistrationRecovery
```

---

# 12. Plugin Process 类型与 Executor

文件：

```text
src/plugins/Core/PluginTypes.h
src/plugins/Core/PluginExecutor.h
```

```cpp
namespace dcp::plugin {

enum class PluginKind
{
    kModel,
    kHost,
};

struct PluginIdentity
{
    std::int64_t pluginId = 0;
    PluginKind kind = PluginKind::kModel;
    std::string name;
    std::string packageVersion;
};

struct PluginDescriptor
{
    PluginIdentity identity;
    std::string contractDigest;
    std::string modelInfoJson;
    std::vector<std::string> capabilities;
};

struct PluginExecuteResult
{
    bool success = false;
    std::string resultJson;
    std::string errorMessage;
};

class PluginExecutor
{
public:
    virtual ~PluginExecutor() = default;
    virtual const PluginDescriptor& Descriptor() const noexcept = 0;
    virtual PluginExecuteResult Execute(
        std::string_view payloadJson) = 0;
    virtual bool Healthy(
        std::string& errorMessage) const = 0;
};

}  // namespace dcp::plugin
```

只有两个实现：

```text
ModelExecutor
HostExecutor
```

---

# 13. PluginIdentityResolver

```cpp
enum class IdentityResolveStatus
{
    kFound,
    kDisabled,
    kNotFound,
    kDatabaseError,
};

struct IdentityResolveResult
{
    IdentityResolveStatus status;
    std::optional<PluginIdentity> identity;
    std::string message;
};

class PluginIdentityResolver
{
public:
    explicit PluginIdentityResolver(
        std::filesystem::path databasePath);

    IdentityResolveResult Resolve(
        PluginKind kind,
        std::string_view name,
        std::string_view packageVersion) const;
};
```

只读 `plugin.db`，不缓存运行状态，不写数据库。

---

# 14. ModelExecutor 与 HostExecutor

文件：

```text
plugins/Model/Executor/ModelExecutor.h/.cpp
plugins/Host/Executor/HostExecutor.h/.cpp
```

接口保持对称：

```cpp
class ModelExecutor final : public PluginExecutor
{
public:
    static std::unique_ptr<ModelExecutor> Load(
        const std::filesystem::path& packageDir,
        PluginIdentityResolver& identities,
        std::string& error);

    const PluginDescriptor& Descriptor() const noexcept override;
    PluginExecuteResult Execute(std::string_view payloadJson) override;
    bool Healthy(std::string& errorMessage) const override;
};

class HostExecutor final : public PluginExecutor
{
public:
    static std::unique_ptr<HostExecutor> Load(
        const std::filesystem::path& packageDir,
        PluginIdentityResolver& identities,
        std::string& error);

    const PluginDescriptor& Descriptor() const noexcept override;
    PluginExecuteResult Execute(std::string_view payloadJson) override;
    bool Healthy(std::string& errorMessage) const override;
};
```

`ModelExecutor` 统一承担：

```text
model_info.json 解析
模型包校验
身份解析
动态库加载
ABI 校验
模型对象生命周期
计算调用
```

`HostExecutor` 统一承担：

```text
plugin.yaml 解析
Host 包校验
身份解析
动态库加载
IPlugin ABI 校验
IPlugin 对象生命周期
capability 调用
```

动态库句柄、符号和实现细节放 `.cpp` 私有 `Impl` 中。

---

# 15. PluginRuntime

文件：

```text
src/plugins/Core/PluginRuntime.h/.cpp
```

公开接口：

```cpp
struct PluginRuntimeOptions
{
    std::size_t maxRunning = 4;
    std::size_t maxQueued = 64;
    std::size_t workerThreads = 4;
    std::size_t maxPayloadBytes = 16 * 1024 * 1024;
    std::size_t maxResultBytes = 32 * 1024 * 1024;
};

class PluginRuntime
{
public:
    PluginRuntime(
        PluginRuntimeOptions options,
        PluginExecutor& executor);
    ~PluginRuntime();

    bool Start(
        brpc::Server& server,
        std::string instanceId,
        std::string& error);

    void Stop();
};
```

实现使用 PImpl；私有实现统一负责：

```text
PluginRuntimeService RPC
同步/异步统一准入
FIFO 队列
执行线程
Execution 记录
结果预算
Stop 状态机
```

Execution 状态：

```text
PENDING
RUNNING
SUCCEEDED
FAILED
```

固定停止合同：

```text
停止接受新请求
排队任务全部 FAILED："Plugin runtime stopping"
等待已运行任务结束
停止线程
终态记录保留到 Runtime 销毁
```

禁止公开：

```text
RuntimeService
ExecutionScheduler
ExecutionStore
PluginResultJson
```

---

# 16. RegistrationSession

文件：

```text
src/plugins/Core/RegistrationSession.h/.cpp
```

```cpp
class RegistrationSession
{
public:
    RegistrationSession(
        RegistrationOptions options,
        const PluginDescriptor& descriptor,
        std::string instanceId,
        std::int64_t processId);

    bool Start();
    void Stop();
};
```

固定链路：

```text
instanceId：进程启动时生成 UUID
processId：getpid()
descriptor：Executor 提供
rpcEndpoint：配置提供 advertise_endpoint
```

注册成功后按 Worker 返回 TTL 续租；Stop 优先 Unregister，再结束线程。

---

# 17. App 与配置合同

目录：

```text
master/App/
worker/App/
standalone/App/
plugins/Model/App/
plugins/Host/App/
```

根目录 `Main.cpp` 只允许：

```text
解析 --config
加载强类型 Config
初始化日志
构造 App
Run
捕获顶层异常
```

配置优先级：

```text
显式 CLI
> YAML
> 代码默认值
```

环境变量只由部署脚本转成 CLI 或配置路径，不在业务代码中形成第二套默认值。

---

# 18. RuntimeDb 合同

路径：

```text
/run/dcp/plugin_runtime.db
```

Schema：

```sql
PRAGMA user_version = 1;
PRAGMA foreign_keys = ON;

CREATE TABLE runtime_meta (
    singleton INTEGER PRIMARY KEY CHECK (singleton = 1),
    owner_pid INTEGER NOT NULL CHECK (owner_pid > 0),
    mode TEXT NOT NULL CHECK (mode IN ('master', 'standalone')),
    ready INTEGER NOT NULL CHECK (ready IN (0, 1))
);

CREATE TABLE worker_runtime (
    worker_endpoint TEXT PRIMARY KEY,
    status TEXT NOT NULL CHECK (status IN ('ONLINE', 'OFFLINE')),
    active_tasks INTEGER NOT NULL CHECK (active_tasks >= 0),
    max_tasks INTEGER NOT NULL CHECK (max_tasks >= 0)
);

CREATE TABLE plugin_runtime (
    instance_id TEXT PRIMARY KEY,
    plugin_id INTEGER NOT NULL CHECK (plugin_id > 0),
    process_id INTEGER NOT NULL CHECK (process_id > 0),
    status TEXT NOT NULL CHECK (status IN ('RUNNING', 'UNKNOWN')),
    worker_endpoint TEXT NOT NULL,
    rpc_endpoint TEXT NOT NULL,
    UNIQUE (rpc_endpoint),
    FOREIGN KEY (worker_endpoint)
        REFERENCES worker_runtime(worker_endpoint)
        ON DELETE CASCADE
);

CREATE INDEX plugin_runtime_plugin_id
    ON plugin_runtime(plugin_id);

CREATE INDEX plugin_runtime_worker
    ON plugin_runtime(worker_endpoint);
```

每次 Master/Standalone 启动删除旧文件并重建。

完整 Snapshot 更新必须使用单事务：

```text
UPSERT Worker ONLINE
DELETE 该 Worker 的旧 Plugin 行
INSERT 当前全部 Plugin 行为 RUNNING
COMMIT
```

Worker 失效：

```text
Worker → OFFLINE
该 Worker Plugin → UNKNOWN
```

RuntimeDb 写失败：

```text
记录日志
标记投影不可用
不改变 WorkerService 内存状态
不影响路由和 Job
```

---

# 19. Proto 两阶段迁移合同

## 19.1 F01 只新增字段，不删除旧字段

`plugin_descriptor.proto`：

```protobuf
message ModelDescriptor {
    string algorithm = 1;
    string model_info_json = 2;
}

message PluginDescriptor {
    int64 plugin_id = 1;
    PluginType type = 2;
    string contract_digest = 3;
    oneof detail {
        ModelDescriptor model = 10;
        HostDescriptor host = 11;
    }
}
```

`plugin_registration.proto`：

```protobuf
RegisterPluginRequest.process_id = 10;
```

`worker_control.proto`：

```protobuf
PluginInstanceSnapshot.process_id = 12;
```

`plugin_runtime.proto`：

```protobuf
PluginHandshakeRequest.expected_contract_digest = 7;
PluginHandshakeResponse.contract_digest = 7;
```

F01 后旧字段仍保留，保证分阶段构建。

## 19.2 F11 最终删除并 reserved

`RegisterPluginRequest`：

```protobuf
reserved 1, 6, 7, 9;
reserved "route_key", "plugin_version",
         "metadata_digest", "model_info_json";

string instance_id = 3;
string rpc_endpoint = 4;
uint32 protocol_version = 5;
dcp.v1.PluginDescriptor plugin_descriptor = 8;
int64 process_id = 10;
```

`RenewLeaseRequest`、`UnregisterPluginRequest`：

```protobuf
reserved 1;
reserved "route_key";
string instance_id = 2;
```

`PluginHandshakeRequest`：

```protobuf
uint32 protocol_version = 1;
reserved 2, 4, 5;
reserved "expected_route_key",
         "expected_plugin_version",
         "expected_metadata_digest";
string expected_instance_id = 3;
string expected_contract_digest = 7;
```

`PluginHandshakeResponse`：

```protobuf
OperationStatus status = 1;
uint32 protocol_version = 2;
reserved 3, 5, 6;
reserved "route_key", "plugin_version", "metadata_digest";
string instance_id = 4;
string contract_digest = 7;
```

`CalculateExecutionRequest`：

```protobuf
reserved 1;
reserved "route_key";
string instance_id = 2;
string payload_json = 3;
```

`StartExecutionRequest`：

```protobuf
string job_id = 1;
reserved 2;
reserved "route_key";
string instance_id = 3;
string payload_json = 4;
```

`GetExecutionRequest`：

```protobuf
string job_id = 1;
reserved 2;
reserved "route_key";
string instance_id = 3;
```

`ReportWorkerSnapshotRequest`：

```protobuf
string endpoint = 1;
string worker_instance_id = 2;
uint64 revision = 3;
reserved 4;
reserved "supported_route_keys";
uint32 active_tasks = 5;
uint32 max_tasks = 6;
repeated PluginInstanceSnapshot plugins = 8;
```

`PluginInstanceSnapshot`：

```protobuf
reserved 1, 2, 4, 5, 6, 10, 11;
reserved "route_key", "plugin_version", "model_info_json",
         "algorithms", "port", "metadata_digest", "plugin_type";

dcp.v1.PluginDescriptor plugin_descriptor = 3;
string instance_id = 7;
string rpc_endpoint = 8;
int64 process_id = 12;
```

字段 8 是 wire-compatible 原位改名：基线名称为 `advertised_endpoint`，F11 最终名称为 `rpc_endpoint`。字段号始终为 8，不得在 F01 新增同义字段，也不得 reserved 旧字段号。F11 必须同步更新发送端、接收端及其测试；Proto JSON 字段名变化只允许发生在 F11。

禁止复用任何 reserved 字段号。

---

# 20. 运维状态合同

`dcpctl status plugins` 默认列固定：

```text
NAME TYPE ID STATUS PID WORKER ENDPOINT
```

状态固定：

```text
RUNNING：
    Worker ONLINE 且存在当前 Runtime 行

UNKNOWN：
    最后已知实例存在，但 Worker OFFLINE

STOPPED：
    plugin.db 中 enabled=1，且不存在任何 Runtime 行
```

多实例一实例一行。

Shell 不解析 Plugin 包、不查询 Plugin ID、不扫描端口、不读取日志推断状态。
