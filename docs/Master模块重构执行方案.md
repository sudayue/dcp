# DCP Master 模块重构执行方案

> ⚠️ **SUPERSEDED**（P-1 对账 2026-07-30）：本文档主体已落地（master-refactor 9 阶段），6 个 Worker 组件 + Job + RouteJobCoordinator 删除均 DONE；剩余收尾归 v3.1 R10。权威状态见 `docs/refactor/historical-plans.md`。保留作历史参考，不作为当前实施依据。

## 1. 任务目标

在不改变现有 HTTP、Proto、Worker、Standalone 和任务状态语义的前提下，对 Master 模块进行职责拆分。

重构目标：

1. 从 `MasterApp` 中提取远程 Worker RPC。
2. 为分布式模式和 Standalone 模式建立统一 Worker 调用边界。
3. 为 `WorkerDirectory` 增加 `route_key -> Worker` 反向索引。
4. 保留 Worker 快照幂等、会话替换、模型目录和轮询调度语义。
5. 将 Job 状态、事件 revision 和并发不变量集中到 `JobRegistry`。
6. 将异步任务流程集中到 `JobManager`。
7. 删除 `RouteJobCoordinator`。
8. 保证 Master 和 Standalone 在每个重构阶段均可构建、测试和运行。

---

# 2. 重构边界

## 2.1 保持不变

本次必须保持：

```text
现有 HTTP 路径
现有 HTTP 成功状态码
现有 Proto 字段
现有 JobState 枚举
现有 Worker 会话身份
现有 Worker RPC 错误转换
现有 Channel 配置
现有 GetTask 专用超时
现有同负载 Worker 轮询
现有重复快照心跳
现有 Job event revision
现有 Standalone 进程内执行行为
现有模型和算法目录查询
现有配置加载边界
```

## 2.2 不新增

本次不增加：

```text
数据库 JobStore
RedisJobStore
SQLiteJobStore
Job 自动过期清理
新的 JobState
独立 worker_id
跨 Worker 自动重试
异步创建 HTTP 202
复杂调度策略接口
独立 WorkerCatalog
新的 Standalone 主动任务刷新语义
```

## 2.3 附带 Bug 修复

本次包含以下明确 Bug 修复：

```text
ReportWorkerSnapshot 响应中的 accepted_revision
改为返回 Master 当前实际接受的 revision。
```

该变更需要独立测试和变更记录。

---

# 3. 必须保持的核心语义

## 3.1 Worker 会话身份

继续使用：

```text
endpoint + worker_instance_id
```

不增加 `worker_id`。

```cpp
struct WorkerSession
{
    std::string endpoint;
    std::string instanceId;

    bool operator==(const WorkerSession& other) const
    {
        return endpoint == other.endpoint &&
               instanceId == other.instanceId;
    }
};

struct WorkerSessionHash
{
    std::size_t operator()(const WorkerSession& session) const noexcept
    {
        const auto endpointHash =
            std::hash<std::string>{}(session.endpoint);
        const auto instanceIdHash =
            std::hash<std::string>{}(session.instanceId);
        return endpointHash ^ (instanceIdHash << 1U);
    }
};

using WorkerSessionSet =
    std::unordered_set<WorkerSession, WorkerSessionHash>;
```

上述三个定义统一放在：

```text
src/master/Worker/WorkerSession.h
```

该头文件使用 `DCP_MASTER_WORKER_WORKER_SESSION_H` include guard，并显式包含 `<cstddef>`、`<functional>`、`<string>` 和 `<unordered_set>`。

`WorkerDirectory`、`JobRegistry` 和 `JobManager` 共享该值类型，不得重复定义，也不得依赖即将删除的 `RouteJobCoordinator.h`。

Worker 调用目标：

```cpp
struct WorkerDispatchTarget
{
    std::string endpoint;
    std::string workerInstanceId;
};
```

不要在该结构中保存与一次调用无关的数据。

---

## 3.2 JobState

直接复用：

```cpp
dcp::v1::JobState
```

现有状态：

```text
JOB_STATE_UNSPECIFIED
JOB_STATE_PENDING
JOB_STATE_RUNNING
JOB_STATE_SUCCEEDED
JOB_STATE_FAILED
```

不增加：

```text
JOB_STATE_CANCELLED
```

保持现有合法转换：

```text
PENDING -> PENDING
PENDING -> RUNNING
PENDING -> SUCCEEDED
PENDING -> FAILED

RUNNING -> RUNNING
RUNNING -> SUCCEEDED
RUNNING -> FAILED
```

终态：

```text
SUCCEEDED
FAILED
```

终态不得转换为其他状态。

---

## 3.3 Job event revision

每个 Job 保存：

```cpp
std::uint64_t acceptedEventRevision = 0;
```

Worker 事件携带：

```cpp
std::uint64_t eventRevision = 0;
```

只有成功应用事件时才更新：

```cpp
acceptedEventRevision = eventRevision;
```

以下情况不得更新：

```text
Job 不存在
WorkerBinding 不匹配
重复或乱序事件
Job 已经终态
Worker 已经失效
状态转换非法
progress 非法
```

---

## 3.4 Worker 快照 revision

保持以下规则：

```text
requestRevision > currentRevision
    应用新快照
    刷新 Worker 存活时间

requestRevision == currentRevision
且内容完全一致
    作为幂等心跳接受
    刷新 Worker 存活时间

requestRevision == currentRevision
但内容不同
    返回冲突
    不刷新存活时间

requestRevision < currentRevision
    返回过期
    不刷新存活时间
```

周期快照即使没有能力变化，也必须刷新 Worker TTL。

---

## 3.5 Worker 选择结果

必须保留现有：

```cpp
WorkerRouteSelectionResult
```

或者与其语义完全等价的带状态结果。

不得退化为：

```cpp
std::optional<WorkerDispatchTarget>
```

必须区分：

```text
route 不存在
    NOT_FOUND

route 存在至少一个未过期的 Worker，但全部满载或被排除
    UNAVAILABLE

route 仅由过期 Worker 提供
    NOT_FOUND

成功选择 Worker
    OK + WorkerDispatchTarget
```

---

## 3.6 同负载调度

继续保持：

1. 选择支持目标 `route_key` 的 Worker。
2. 过滤失效 Worker。
3. 过滤满载 Worker。
4. 过滤调用方排除的 endpoint。
5. 选择最低负载率。
6. 在相同最低负载率 Worker 中轮询。

不能改为固定选择 endpoint 字典序最小值。

---

# 4. 目标目录

```text
src/master/
├── MasterApp.h
├── MasterApp.cpp
│
├── Gateway/
│   ├── MasterHttpGateway.h
│   ├── MasterHttpGateway.cpp
│   ├── WorkerControlGateway.h
│   └── WorkerControlGateway.cpp
│
├── Worker/
│   ├── WorkerSession.h
│   ├── WorkerExecutionPort.h
│   ├── WorkerClient.h
│   ├── WorkerClient.cpp
│   ├── WorkerDirectory.h
│   ├── WorkerDirectory.cpp
│   ├── WorkerRouter.h
│   └── WorkerRouter.cpp
│
├── Job/
│   ├── JobRegistry.h
│   ├── JobRegistry.cpp
│   ├── JobManager.h
│   └── JobManager.cpp
│
├── Scheduler/
│   ├── WorkerChannelPool.h
│   └── WorkerChannelPool.cpp
│
├── Application/
│   └── ...
│
└── Proto/
    └── ...
```

Standalone 新增：

```text
src/standalone/
├── StandaloneWorkerExecution.h
└── StandaloneWorkerExecution.cpp
```

最终删除：

```text
src/master/Job/RouteJobCoordinator.h
src/master/Job/RouteJobCoordinator.cpp
```

本轮暂不删除：

```text
src/master/Application/
```

该目录中的模型和算法相关类型仍被实际使用。

---

# 5. 总体依赖关系

```text
MasterHttpGateway
    ├── WorkerRouter
    ├── JobManager
    └── WorkerDirectory
            仅用于模型和算法只读查询

WorkerControlGateway
    ├── WorkerDirectory
    └── JobManager

JobManager
    ├── JobRegistry
    └── WorkerRouter

WorkerRouter
    ├── WorkerDirectory
    └── WorkerExecutionPort
```

分布式模式：

```text
WorkerExecutionPort
    ↑
WorkerClient
    ↓
brpc Worker Service
```

Standalone 模式：

```text
WorkerExecutionPort
    ↑
StandaloneWorkerExecution
    ↓
WorkerComponent
```

---

# 6. WorkerExecutionPort

## 6.1 文件

新建：

```text
src/master/Worker/WorkerExecutionPort.h
```

该文件统一定义：

```text
WorkerDispatchTarget
StartTaskCommand
CalculateTaskCommand
GetTaskCommand

RouteJobDispatchResult
RouteCalculationDispatchResult
RefreshTaskResult

WorkerExecutionPort
```

---

## 6.2 命令结构

```cpp
struct StartTaskCommand
{
    WorkerDispatchTarget target;

    std::string jobId;
    std::string routeKey;
    std::string payloadJson;
};

struct CalculateTaskCommand
{
    WorkerDispatchTarget target;

    std::string routeKey;
    std::string payloadJson;
};

struct GetTaskCommand
{
    WorkerDispatchTarget target;

    std::string jobId;
};
```

远程和 Standalone 两种实现必须使用完全相同的命令类型。

---

## 6.3 结果结构

以下类型必须从：

```text
src/master/Job/RouteJobCoordinator.h
```

原样迁移到：

```text
src/master/Worker/WorkerExecutionPort.h
```

包括：

```text
RouteJobDispatchResult
RouteCalculationDispatchResult
RefreshTaskResult
```

迁移要求：

1. 字段类型原样保留。
2. 字段默认值原样保留。
3. 不改变错误表达方式。
4. 不增加 JSON 序列化。
5. 不重新设计数据模型。

必须保留：

```cpp
google::protobuf::Struct result;
```

不得改成：

```cpp
std::string resultJson;
```

必须保留：

```cpp
bool fetched = false;
```

必须保留：

```cpp
dcp::v1::JobState state =
    dcp::v1::JOB_STATE_UNSPECIFIED;
```

不得将默认状态改为：

```cpp
JOB_STATE_PENDING
```

原因：

```text
UNSPECIFIED + fetched == false
表示没有获得有效 Worker 任务快照。

PENDING 不能用于表达查询失败或未获取状态。
```

具体结构以当前 `RouteJobCoordinator.h` 中的真实定义为唯一依据，直接移动，不手工重写。

---

## 6.4 接口

```cpp
class WorkerExecutionPort
{
public:
    virtual ~WorkerExecutionPort() = default;

    virtual RouteJobDispatchResult StartTask(
        const StartTaskCommand& command) = 0;

    virtual RouteCalculationDispatchResult CalculateTask(
        const CalculateTaskCommand& command) = 0;

    virtual RefreshTaskResult GetTask(
        const GetTaskCommand& command) = 0;
};
```

该接口不负责：

```text
Worker 选择
Job 创建
Job 状态更新
jobId 生成
跨 Worker 重试
Worker 快照管理
```

---

# 7. WorkerClient

## 7.1 定位

`WorkerClient` 是分布式模式的远程 Worker Adapter：

```cpp
class WorkerClient final : public WorkerExecutionPort
{
    // ...
};
```

文件：

```text
src/master/Worker/WorkerClient.h
src/master/Worker/WorkerClient.cpp
```

---

## 7.2 配置

完整保留当前 Worker Channel 配置：

```text
connect_timeout
timeout
max_retry
```

保留当前 GetTask 查询专用超时。

可定义：

```cpp
struct WorkerClientOptions
{
    WorkerChannelOptions channelOptions;
    int getTaskTimeoutMs = 1000;
};
```

实际字段和默认值以当前配置对象为准。

不得将所有超时合并成一个 `rpcTimeout`。

---

## 7.3 实现

```cpp
class WorkerClient final : public WorkerExecutionPort
{
public:
    WorkerClient(
        WorkerChannelPool& channelPool,
        const WorkerClientOptions& options);

    RouteJobDispatchResult StartTask(
        const StartTaskCommand& command) override;

    RouteCalculationDispatchResult CalculateTask(
        const CalculateTaskCommand& command) override;

    RefreshTaskResult GetTask(
        const GetTaskCommand& command) override;

private:
    WorkerChannelPool& m_channelPool;
    WorkerClientOptions m_options;
};
```

继续复用：

```text
WorkerChannelPool
```

不要在 `WorkerClient` 中建立第二套 Channel 缓存。

---

## 7.4 GetTask 结果

只有成功获得有效 Worker 任务快照时：

```cpp
result.fetched = true;
```

并设置：

```text
state
progress
result
error
```

以下情况：

```text
Channel 获取失败
Controller 失败
RPC 超时
Worker 返回非 OK
响应缺失有效任务状态
```

必须保持：

```cpp
result.fetched = false;
result.state = JOB_STATE_UNSPECIFIED;
```

不得将查询失败转换为 `PENDING`。

---

## 7.5 错误行为

保留现有远程调用行为：

```text
连接失败
Controller 失败
RPC 超时
Worker 响应非 OK
Proto 响应错误
```

统一转换为当前已有结果类型。

WorkerClient：

```text
不选择 Worker
不保存 Job
不进行跨 Worker 重试
不判断任务状态转换
```

---

# 8. StandaloneWorkerExecution

## 8.1 定位

Standalone 使用进程内 Worker Adapter：

```cpp
class StandaloneWorkerExecution final
    : public WorkerExecutionPort
{
    // ...
};
```

文件：

```text
src/standalone/StandaloneWorkerExecution.h
src/standalone/StandaloneWorkerExecution.cpp
```

---

## 8.2 当前行为边界

当前 Standalone 只注入：

```text
StartTask
CalculateTask
```

没有独立的 `GetTask` 刷新 Lambda。

因此本次实际迁移的是：

```text
两个现有 Lambda
```

不得在文档和提交中表述为迁移三个现有 Lambda。

---

## 8.3 接口

```cpp
class StandaloneWorkerExecution final
    : public WorkerExecutionPort
{
public:
    explicit StandaloneWorkerExecution(
        WorkerComponent& workerComponent);

    RouteJobDispatchResult StartTask(
        const StartTaskCommand& command) override;

    RouteCalculationDispatchResult CalculateTask(
        const CalculateTaskCommand& command) override;

    RefreshTaskResult GetTask(
        const GetTaskCommand& command) override;

private:
    WorkerComponent& m_workerComponent;
};
```

---

## 8.4 StartTask 和 CalculateTask

迁移当前 Standalone 中的进程内调用逻辑：

```text
StandaloneApp Lambda
    ↓
StandaloneWorkerExecution
    ↓
WorkerComponent
```

不经过 brpc。

保持原有请求、结果和错误转换行为。

---

## 8.5 GetTask

为了满足统一接口，Standalone Adapter 必须实现 `GetTask()`。

但本次不新增 Standalone 主动刷新行为。

第一版实现：

```cpp
RefreshTaskResult StandaloneWorkerExecution::GetTask(
    const GetTaskCommand& command)
{
    RefreshTaskResult result;

    result.fetched = false;
    result.state =
        dcp::v1::JOB_STATE_UNSPECIFIED;

    return result;
}
```

具体未获取状态下的 OperationStatus 保持与当前任务查询逻辑兼容。

JobManager 收到：

```cpp
fetched == false
```

时：

```text
不得调用 ApplyWorkerRefresh
不得修改 JobRecord
继续返回当前本地缓存记录
```

未来若要调用 `WorkerComponent::GetTask()` 实现 Standalone 主动刷新，必须作为独立行为变更：

```text
feat(standalone): 支持本地异步任务主动刷新
```

不能混入本次结构重构。

---

# 9. WorkerDirectory

## 9.1 类型要求

不得在方案或实现中引入不存在的：

```cpp
dcp::v1::WorkerSnapshot
```

继续使用当前项目真实类型：

```text
ReportWorkerSnapshotRequest
WorkerPluginSnapshot
当前 WorkerDirectory 内部快照类型
```

具体方法签名以当前代码为准。

不得无必要重新定义新的快照 DTO。

---

## 9.2 字段要求

保持真实协议字段名：

```text
active_tasks
max_tasks
supported_route_keys
```

不得改写为：

```text
active_executions
max_executions
```

内部 C++ 成员可以遵循项目现有命名，但其数据来源必须对应真实 Proto 字段。

---

## 9.3 继续承担的职责

本轮 WorkerDirectory 继续负责：

```text
Worker 注册
Worker 会话替换
Worker 注销
Worker 快照
快照 revision
Worker TTL
route_key 路由
负载调度
同负载轮询
PluginDescriptor
ListModels
ListAlgorithms
模型冲突检查
```

本轮不拆分 WorkerCatalog。

---

## 9.4 内部索引

保留当前 Worker 主表：

```cpp
std::unordered_map<std::string, WorkerState> m_workers;
```

其中 key 继续为：

```text
endpoint
```

新增：

```cpp
std::unordered_map<
    std::string,
    std::unordered_set<std::string>>
    m_workerEndpointsByRoute;
```

含义：

```text
routeKey -> endpoint 集合
```

继续保留或增加：

```cpp
std::unordered_map<std::string, std::size_t>
    m_roundRobinCursorByRoute;
```

---

## 9.5 注册结果

```cpp
struct WorkerRegisterResult
{
    bool accepted = false;
    std::optional<WorkerSession> replacedSession;
};
```

语义：

### endpoint 不存在

```text
创建新会话
replacedSession 为空
```

### endpoint 存在且 instanceId 相同

```text
幂等成功
replacedSession 为空
```

### endpoint 存在且 instanceId 不同

```text
返回旧 WorkerSession
清理旧 routeKey 索引
清理旧快照和 PluginDescriptor
创建新会话
```

---

## 9.6 快照处理

快照路径保留 Master 重启后的自愈：

```text
endpoint 不存在
    可以通过快照创建会话

endpoint 存在且 instanceId 相同
    正常处理

endpoint 存在但 instanceId 不同
    拒绝
    不允许快照替换实例
```

显式实例替换只能通过 Worker 注册 RPC。

---

## 9.7 快照 revision 矩阵

| 情况 | 更新内容 | 刷新 TTL | accepted_revision |
|---|---:|---:|---:|
| revision 更大且有效 | 是 | 是 | 新 revision |
| revision 相同且内容相同 | 否 | 是 | 当前 revision |
| revision 相同但内容不同 | 否 | 否 | 当前 revision |
| revision 更小 | 否 | 否 | 当前 revision |
| instanceId 不匹配 | 否 | 否 | 当前 revision |

`accepted_revision` 必须返回 Master 当前实际接受的 revision。

---

## 9.8 快照内容比较

使用当前真实快照类型比较。

至少比较所有影响 Worker 可调度状态和目录视图的字段：

```text
supported_route_keys
active_tasks
max_tasks
PluginDescriptor
模型信息
算法信息
其他现有快照业务字段
```

不比较：

```text
接收时间
本地 updatedAt
Controller 信息
```

不得因为字段命名假设而重新设计协议。

---

## 9.9 Worker 选择

继续返回：

```cpp
WorkerRouteSelectionResult
```

选择结果必须保留：

```text
NOT_FOUND
UNAVAILABLE
OK + Worker 目标
```

选择步骤：

1. 查询 `m_workerEndpointsByRoute`。
2. route 索引不存在或为空时返回 `NOT_FOUND`。
3. 读取候选 Worker。
4. 过滤不存在的 endpoint。
5. 过滤过期 Worker。
6. 过滤后没有未过期且支持该 route 的 Worker 时，返回 `NOT_FOUND`。
7. 过滤满载 Worker。
8. 过滤调用方排除的 Worker。
9. 如果至少存在一个未过期且支持该 route 的 Worker，但没有可用候选，返回 `UNAVAILABLE`。
10. 找到最低负载率。
11. 在同负载候选中轮询。
12. 返回选中 Worker 副本。
13. 释放锁后再进行调用。

这一判定必须保持当前实现语义：`routeExists` 只能由“未过期且支持目标 route”的 Worker 置为 `true`。

---

## 9.10 route 索引一致性

以下操作必须同时维护：

```text
m_workers
m_workerEndpointsByRoute
m_roundRobinCursorByRoute
```

包括：

```text
新快照应用
Worker 注册替换
Worker 注销
Worker 超时删除
route 能力变化
```

不得持锁执行 Worker RPC 或调用外部回调。

---

# 10. WorkerRouter

## 10.1 定位

WorkerRouter 负责：

```text
根据 routeKey 选择 Worker
校验固定 Worker 会话
调用 WorkerExecutionPort
保留 WorkerDirectory 的选择状态语义
```

不负责：

```text
生成 jobId
保存 Job
event revision
状态转换
任务扫描
```

---

## 10.2 接口

```cpp
class WorkerRouter
{
public:
    WorkerRouter(
        WorkerDirectory& workerDirectory,
        WorkerExecutionPort& workerExecution);

    WorkerRouteSelectionResult ResolveRoute(
        const std::string& routeKey);

    RouteCalculationDispatchResult Calculate(
        const std::string& routeKey,
        const std::string& payloadJson);

    RouteJobDispatchResult StartTask(
        const WorkerDispatchTarget& target,
        const std::string& jobId,
        const std::string& routeKey,
        const std::string& payloadJson);

    RefreshTaskResult GetTask(
        const WorkerDispatchTarget& target,
        const std::string& jobId);

    bool IsWorkerAvailable(
        const WorkerDispatchTarget& target) const;

private:
    WorkerDirectory& m_workerDirectory;
    WorkerExecutionPort& m_workerExecution;
};
```

`ResolveRoute()` 直接保留或映射当前 `WorkerRouteSelectionResult`，不得压缩成 optional。

---

## 10.3 同步调用

```text
WorkerRouter::Calculate
    ↓
WorkerDirectory::SelectRouteForTask
    ↓
保留 NOT_FOUND / UNAVAILABLE
    ↓
构造 CalculateTaskCommand
    ↓
WorkerExecutionPort::CalculateTask
```

---

## 10.4 异步调用

不得提供：

```cpp
StartJob(routeKey, jobId, payload);
```

异步流程必须拆分：

```text
ResolveRoute
    ↓
CreatePendingJob
    ↓
StartTask(固定 WorkerDispatchTarget)
```

WorkerRouter 的 `StartTask()` 不得重新选择 Worker。

---

## 10.5 GetTask

使用 JobRecord 中固定的 WorkerBinding。

不得因原 Worker 失效而选择其他 Worker。

返回 `RefreshTaskResult` 时保持：

```text
protobuf Struct result
fetched
UNSPECIFIED 默认状态
```

---

# 11. JobRecord

```cpp
struct JobRecord
{
    std::string jobId;
    std::string routeKey;

    std::string workerEndpoint;
    std::string workerInstanceId;

    dcp::v1::JobState state =
        dcp::v1::JOB_STATE_PENDING;

    std::uint32_t progressPercent = 0;

    google::protobuf::Struct result;
    std::string errorMessage;

    std::uint64_t acceptedEventRevision = 0;

    std::chrono::steady_clock::time_point updatedAt;
};
```

本轮不增加：

```text
Job TTL
自动删除时间
system_clock 过期判断
数据库字段
```

---

# 12. JobRegistry

## 12.1 定位

JobRegistry 是维护 Job 并发不变量的深模块。

它在同一临界区维护：

```text
WorkerBinding
event revision
状态转换
progress 单调性
终态保护
事件与主动刷新并发
事件与 Worker 失效并发
事件与分发结果并发
```

---

## 12.2 接口

`JobEventApplyResult` 从：

```text
src/master/Job/RouteJobCoordinator.h
```

原样迁移到：

```text
src/master/Job/JobRegistry.h
```

字段类型、默认值和错误表达方式均不变：

```cpp
struct JobEventApplyResult
{
    dcp::v1::OperationCode code =
        dcp::v1::OPERATION_CODE_INTERNAL_ERROR;
    std::string message;
    std::uint64_t acceptedRevision = 0;
};
```

`JobRegistry.h` 同时引用 `WorkerSession.h` 中唯一的 `WorkerSessionSet` 定义。

```cpp
class JobRegistry
{
public:
    bool CreatePendingJob(
        const JobRecord& record);

    std::optional<JobRecord> FindJob(
        const std::string& jobId) const;

    JobEventApplyResult ApplyWorkerEvent(
        const dcp::v1::ReportJobEventRequest& request,
        bool workerAvailable);

    bool ApplyWorkerRefresh(
        const std::string& jobId,
        const WorkerDispatchTarget& worker,
        const RefreshTaskResult& refreshResult);

    bool ApplyDispatchFailure(
        const std::string& jobId,
        const std::string& errorMessage);

    std::size_t FailJobsForWorker(
        const std::string& endpoint,
        const std::string& workerInstanceId,
        const std::string& errorMessage);

    WorkerSessionSet ListActiveWorkerSessions() const;

    std::size_t FailJobsForWorkers(
        const WorkerSessionSet& unavailableWorkers,
        const std::string& errorMessage);

    std::vector<JobRecord> ListActiveJobs() const;

private:
    static bool IsTerminal(
        dcp::v1::JobState state);

    static bool IsValidTransition(
        dcp::v1::JobState currentState,
        dcp::v1::JobState nextState);

private:
    mutable bthread::Mutex m_mutex;

    std::unordered_map<std::string, JobRecord>
        m_jobs;
};
```

锁类型以当前项目实际并发模型为准。

---

## 12.3 ApplyWorkerEvent 校验顺序

必须严格保持以下顺序：

### 第一步：查找 Job

Job 不存在：

```text
返回 NOT_FOUND
acceptedRevision = 0
```

### 第二步：校验 WorkerBinding

校验：

```text
endpoint
worker_instance_id
```

与 JobRecord 完全一致。

不匹配时：

```text
拒绝事件
不修改 Job
不修改 acceptedEventRevision
返回当前 acceptedEventRevision
```

### 第三步：优先处理重复、乱序和终态

在检查 Worker 可用性之前，先检查：

```text
eventRevision <= acceptedEventRevision
或者
Job 当前已经终态
```

命中时：

```text
返回 ALREADY_EXISTS
不修改 Job
不检查 Worker 可用性造成的失败转换
不修改 acceptedEventRevision
```

该顺序必须保留。

否则会产生回归：

```text
重复旧事件到达
    ↓
Worker 此时已过期
    ↓
错误地将非终态 Job 标记 FAILED
```

### 第四步：检查 Worker 可用性

只有事件不是重复事件、乱序事件，且 Job 尚未终态时，才检查：

```text
workerAvailable
```

当 Worker 已失效：

```text
state = JOB_STATE_FAILED
progressPercent = 100
errorMessage = "事件来源 Worker 已失效或快照过期"
updatedAt = steady_clock::now()
```

同时：

```text
不更新 acceptedEventRevision
```

返回：

```text
UNAVAILABLE
acceptedRevision = 当前 acceptedEventRevision
```

### 第五步：校验状态和 progress

Worker 有效时校验：

```text
状态转换是否合法
progress 是否在 0～100
progress 是否不回退
结果与错误字段是否符合当前状态要求
```

### 第六步：应用事件

全部校验通过后原子更新：

```text
state
progressPercent
result
errorMessage
acceptedEventRevision
updatedAt
```

其中：

```cpp
acceptedEventRevision = request.event_revision();
```

---

## 12.4 ApplyWorkerEvent 流程概览

```text
Find Job
    ↓
Validate WorkerBinding
    ↓
Duplicate revision OR terminal Job?
    ├── Yes -> ALREADY_EXISTS
    └── No
          ↓
    Worker available?
        ├── No -> FAILED + progress 100
        │        不更新 revision
        │        返回 UNAVAILABLE
        └── Yes
              ↓
        Validate transition/progress
              ↓
        Apply event and revision
```

---

## 12.5 必须增加的回归测试

```text
非终态 Job 已接受 revision=5
Worker 已过期
再次收到 revision=5
    -> 返回 ALREADY_EXISTS
    -> Job 不得改为 FAILED
    -> acceptedEventRevision 仍为 5
```

还需覆盖：

```text
终态 Job 收到更高 revision，Worker 已过期
    -> 返回终态重复事件结果
    -> 不因 Worker 过期改变终态

新 revision 来自过期 Worker
    -> 非终态 Job 标记 FAILED
    -> progress 100
    -> 不更新 acceptedEventRevision
```

---

## 12.6 ApplyWorkerRefresh

只有：

```cpp
refreshResult.fetched == true
```

时才允许调用。

如果：

```cpp
refreshResult.fetched == false
```

则：

```text
不修改 Job
不修改 state
不修改 progress
不修改 result
不修改 acceptedEventRevision
```

有效刷新时，在同一把锁内校验：

```text
Job 存在
WorkerBinding 匹配
Job 尚未终态
状态转换合法
progress 不回退
progress 不超过 100
```

主动刷新永远不更新：

```text
acceptedEventRevision
```

---

## 12.7 ApplyDispatchFailure

任何 StartTask 非 OK 结果均调用。

处理规则：

```text
Job 不存在
    返回失败

Job 已由提前事件推进到终态
    不覆盖终态

Job 仍为非终态
    state = FAILED
    progressPercent = 100
    errorMessage = dispatch error
    updatedAt = now
```

---

## 12.8 Worker 批量失效

周期扫描不得对每个 Job 分别调用一次全表扫描。

流程：

```text
ListActiveWorkerSessions
    ↓
对唯一 WorkerSession 检查可用性
    ↓
收集 unavailableSessions
    ↓
FailJobsForWorkers
```

复杂度：

```text
O(J + S)
```

其中：

```text
J = 活跃 Job 数
S = 唯一 Worker 会话数
```

---

# 13. JobManager

## 13.1 职责

JobManager 负责：

```text
生成 jobId
选择 Worker
先创建 PENDING Job
发送 StartTask
处理分发结果
查询 Job
主动刷新
接收 Worker 事件
处理 Worker 会话失效
周期扫描
生命周期管理
```

状态和 revision 不变量由 JobRegistry 维护。

---

## 13.2 异步创建顺序

严格执行：

```text
1. 校验 routeKey 和 payload
2. 生成 jobId
3. WorkerRouter::ResolveRoute
4. 构造固定 WorkerBinding 的 PENDING JobRecord
5. JobRegistry::CreatePendingJob
6. WorkerRouter::StartTask
7. 处理 StartTask 结果
8. 返回 jobId
```

关键不变量：

```text
Worker 收到 StartTask 之前，
Master 中必须已经存在对应 JobRecord。
```

Registry 插入失败：

```text
不得调用 Worker
```

---

## 13.3 StartTask 结果矩阵

### OK

```text
保留当前 Job 状态
等待 Worker event 或主动刷新
```

### 任意非 OK

包括：

```text
业务拒绝
连接失败
网络错误
Controller 失败
RPC 超时
Worker 返回非 OK
Standalone 本地调用失败
```

统一调用：

```cpp
m_jobRegistry.ApplyDispatchFailure(
    jobId,
    dispatchResult.message);
```

同时：

```text
不重试
不重新选择 Worker
不向其他 Worker 重放
```

---

## 13.4 Job 查询

流程：

```text
FindJob
    ↓
终态
    直接返回
    ↓
未达到刷新阈值
    返回本地状态
    ↓
绑定 Worker 失效
    将 Job 失败
    ↓
WorkerRouter::GetTask
    ↓
fetched == false
    不更新 Job，返回当前缓存
    ↓
fetched == true
    JobRegistry::ApplyWorkerRefresh
```

Standalone 当前 `GetTask()` 返回 `fetched=false`，因此不会新增主动刷新行为。

---

## 13.5 Worker JobEvent

JobManager：

1. 根据 endpoint 和 instanceId 判断 Worker 是否有效。
2. 将原始事件和 `workerAvailable` 传给 JobRegistry。
3. 返回 JobRegistry 提供的 status 和 acceptedRevision。

JobManager 不重复实现：

```text
revision 检查
终态检查
状态转换
progress 检查
Worker 失效状态更新
```

---

## 13.6 生命周期

```cpp
class JobManager
{
public:
    bool Start();
    void Stop();

    ~JobManager();
};
```

要求：

```text
Start 幂等
Stop 幂等
Stop 必须等待扫描线程退出
扫描线程退出前 WorkerRouter 和 JobRegistry 必须存活
```

---

# 14. WorkerControlGateway

## 14.1 RegisterWorker

```text
WorkerDirectory::RegisterWorker
    ↓
返回 replacedSession
    ↓
JobManager::FailJobsForWorker(oldSession)
```

---

## 14.2 ReportWorkerSnapshot

继续使用当前真实请求类型：

```text
ReportWorkerSnapshotRequest
```

不得使用不存在的 `WorkerSnapshot` 类型。

响应：

```text
accepted_revision =
    Master 当前实际接受的 revision
```

---

## 14.3 ReportJobEvent

返回：

```text
JobRegistry 当前 acceptedEventRevision
```

重复、乱序、终态、失效 Worker 等分支必须使用 Registry 返回结果。

---

## 14.4 UnregisterWorker

注销成功后：

```text
JobManager::FailJobsForWorker(
    endpoint,
    workerInstanceId,
    "Worker 已注销")
```

---

# 15. MasterHttpGateway

依赖：

```text
WorkerRouter
JobManager
WorkerDirectory
```

职责：

```text
WorkerRouter
    同步计算

JobManager
    异步创建和查询

WorkerDirectory
    ListModels 和 ListAlgorithms
```

保持现有 HTTP 状态码。

不得直接依赖：

```text
WorkerClient
WorkerExecutionPort
JobRegistry
WorkerChannelPool
```

---

# 16. MasterApp 生命周期

保持现有配置边界：

```text
MasterMain
    -> 加载配置
    -> 初始化日志
    -> 构造 MasterAppOptions
    -> MasterApp
```

保留：

```text
两个 brpc::Server
m_started
m_componentsInitialized
RunUntilAskedToQuit()
IsWorkerRegistered()
```

停止顺序：

```text
1. 设置停止状态
2. Stop 两个 brpc Server
3. Join 两个 brpc Server
4. JobManager::Stop()
5. 释放 Gateway
6. 释放 JobManager
7. 释放 JobRegistry
8. 释放 WorkerRouter
9. 释放 WorkerClient
10. 释放 WorkerChannelPool
11. 释放 WorkerDirectory
```

必须保证：

```text
Server Join 前 Gateway 存活
JobManager Stop 前 Router 和 Registry 存活
WorkerClient 释放前 ChannelPool 存活
```

---

# 17. StandaloneApp 生命周期

## 17.1 装配

```text
WorkerComponent
    ↓
StandaloneWorkerExecution
    ↓
WorkerRouter
    ↓
JobManager
```

Standalone 继续维护本地 WorkerDirectory 和本地快照。

删除：

```text
m_routeJobCoordinator
```

---

## 17.2 停止顺序

必须改为：

```text
1. 停止并 Join 北向 HTTP Server
2. 保持 JobManager 存活
3. 保持 WorkerComponent JobEvent 回调绑定
4. 调用 WorkerComponent::StopAll()
5. 等待 WorkerComponent 内部任务和线程全部退出
6. 处理 StopAll 期间产生的最后一批 JobEvent
7. 解绑 WorkerComponent JobEvent 回调
8. JobManager::Stop()
9. 释放 MasterHttpGateway
10. 释放 JobManager
11. 释放 JobRegistry
12. 释放 WorkerRouter
13. 释放 StandaloneWorkerExecution
14. 释放 WorkerComponent
15. 释放 WorkerDirectory
```

不得在 WorkerComponent 内部线程退出前解绑回调。

否则：

```text
最后产生的 SUCCEEDED/FAILED 事件可能直接丢失。
```

如果 `WorkerComponent::StopAll()` 本身不等待内部线程退出，必须在其后调用对应 Join/Wait 接口。

只有确认：

```text
不会再产生 JobEvent
```

后，才能解绑回调。

---

# 18. CMake

新增 Master 核心源加入：

```text
dcp_master_core
```

不是直接加入 `dcp_master` 可执行目标。

增加：

```text
Worker/WorkerClient.cpp
Worker/WorkerRouter.cpp
Job/JobRegistry.cpp
Job/JobManager.cpp
```

Standalone target 增加：

```text
StandaloneWorkerExecution.cpp
```

删除：

```text
Job/RouteJobCoordinator.cpp
```

每阶段必须同时验证：

```text
dcp_master
dcp_standalone
```

---

# 19. 测试计划

## 19.1 WorkerExecutionPort 类型迁移

覆盖或通过编译保证：

```text
RouteCalculationDispatchResult 使用 protobuf Struct
RefreshTaskResult 保留 fetched
RefreshTaskResult 默认 state 为 UNSPECIFIED
无 JSON 字符串替代 protobuf Struct
结果结构只有一份定义
```

---

## 19.2 WorkerDirectory

覆盖：

```text
首次注册
重复注册
实例替换
快照自愈
instanceId 不匹配
新 revision
重复相同 revision
相同 revision 冲突
旧 revision
accepted_revision 返回当前 revision
route 不存在返回 NOT_FOUND
route 仅由过期 Worker 提供时返回 NOT_FOUND
route 存在但满载返回 UNAVAILABLE
同负载轮询
active_tasks/max_tasks 映射
模型和算法目录保持
```

---

## 19.3 JobRegistry

覆盖：

```text
Job 不存在
WorkerBinding 不匹配
重复 revision
乱序 revision
终态事件
过期 Worker 的新事件
过期 Worker 的重复事件
过期 Worker 的终态事件
PENDING -> SUCCEEDED
progress 回退
progress 超过 100
主动刷新 fetched=false
主动刷新 fetched=true
主动刷新不更新 revision
DispatchFailure 与提前终态事件并发
批量 Worker 失效
```

必须增加：

```text
过期 Worker 发来重复事件
    -> ALREADY_EXISTS
    -> Job 不得标记 FAILED
```

---

## 19.4 Standalone

覆盖：

```text
StartTask 本地调用
CalculateTask 本地调用
GetTask 返回 fetched=false
GetTask 不修改 Job
事件先于 StartTask 返回
StopAll 期间最后终态事件仍被处理
内部线程退出后才解绑回调
关闭期间无悬空访问
```

---

## 19.5 JobManager

覆盖：

```text
先建记录后分发
Registry 插入失败不调用 Worker
StartTask 任意非 OK 失败
非 OK 不重试
非 OK 不切换 Worker
终态查询不刷新
未达到阈值不刷新
fetched=false 不更新
fetched=true 应用刷新
Worker 失效
扫描线程 Start/Stop
扫描复杂度不退化为 O(J²)
```

---

# 20. 每阶段统一门禁

每个阶段完成后必须运行：

```bash
./scripts/build.sh
./scripts/run_tests.sh
```

实际脚本不同则使用项目现有等价命令。

每阶段检查：

```text
修改文件已格式化
dcp_master 构建通过
dcp_standalone 构建通过
全部已有测试通过
新增测试通过
无新增编译警告
CMake 已同步
README 已同步
无重复类型
无新旧调用链长期并存
```

阶段门禁失败：

```text
不得继续下一阶段
```

---

# 21. 执行顺序

## 阶段一：行为特征测试

补充：

```text
Worker 快照 revision
NOT_FOUND/UNAVAILABLE 区分
route 仅由过期 Worker 提供时返回 NOT_FOUND
同负载轮询
Job event 校验顺序
过期 Worker 重复事件
结果类型默认语义
Standalone 停止期间最后事件
```

不修改生产行为。

---

## 阶段二：迁移 Worker 执行类型

1. 创建 `WorkerExecutionPort.h`。
2. 原样移动三个 Result。
3. 定义三个 Command。
4. 更新 RouteJobCoordinator include。
5. 删除旧类型定义。
6. 构建 Master 和 Standalone。
7. 运行全部测试。

---

## 阶段三：提取 WorkerClient

1. 实现 WorkerExecutionPort。
2. 迁移 RPC Lambda。
3. 保留 ChannelPool。
4. 保留全部超时和 retry。
5. 保留 protobuf Struct 和 fetched。
6. 运行统一门禁。

---

## 阶段四：优化 WorkerDirectory

1. 新建 WorkerSession.h，迁移 WorkerSession 并定义 WorkerSessionHash/WorkerSessionSet。
2. 增加 routeKey 反向索引。
3. 保留当前快照类型和字段。
4. 保留 WorkerRouteSelectionResult。
5. 保留 NOT_FOUND/UNAVAILABLE，其中仅有过期 Worker 时继续返回 NOT_FOUND。
6. 保留轮询。
7. 修复 accepted_revision。
8. 运行统一门禁。

---

## 阶段五：建立 StandaloneWorkerExecution

1. 迁移现有 StartTask Lambda。
2. 迁移现有 CalculateTask Lambda。
3. 实现兼容性的 GetTask，返回 `fetched=false`。
4. 不新增 Standalone 主动刷新。
5. 运行统一门禁。

---

## 阶段六：建立 JobRegistry

1. 迁移 JobRecord。
2. 原样迁移 JobEventApplyResult 到 JobRegistry.h。
3. 引用 WorkerSession.h 中的 WorkerSessionSet。
4. 迁移 Map 和锁。
5. 实现原子事件处理。
6. 严格应用事件校验顺序。
7. 实现刷新、分发失败和 Worker 失效。
8. 实现批量扫描。
9. 运行并发测试和统一门禁。

---

## 阶段七：建立 WorkerRouter

1. 保留 WorkerRouteSelectionResult。
2. 迁移同步路由。
3. 提供异步 ResolveRoute。
4. 提供固定 Worker StartTask。
5. 提供固定 Worker GetTask。
6. 运行统一门禁。

---

## 阶段八：建立 JobManager

1. 迁移任务创建。
2. 保持先记录后分发。
3. 迁移查询和事件。
4. 处理 fetched=false。
5. 增加 Start/Stop。
6. 删除 RouteJobCoordinator。
7. 运行统一门禁。

---

## 阶段九：收敛 Gateway 和 App

1. 更新 MasterHttpGateway。
2. 更新 WorkerControlGateway。
3. 更新 MasterApp。
4. 更新 StandaloneApp。
5. 修正停止顺序。
6. 更新 CMake。
7. 运行统一门禁。

---

## 阶段十：最终清理

1. 删除 RouteJobCoordinator 残留。
2. 删除旧 Lambda 和旧类型。
3. 更新 README 和架构文档。
4. Debug 构建。
5. Release 构建。
6. 全部测试。
7. 编译警告检查。
8. 格式化检查。

---

# 22. 最终验收条件

## 类型一致性

- [x] Result 类型从旧头文件原样迁移。
- [x] `result` 继续使用 `google::protobuf::Struct`。
- [x] `RefreshTaskResult` 保留 `fetched`。
- [x] 默认状态为 `JOB_STATE_UNSPECIFIED`。
- [x] 不存在重复结果类型。
- [x] 不引入额外 JSON 序列化。

## WorkerDirectory

- [x] 使用真实快照类型。
- [x] 使用 `active_tasks/max_tasks`。
- [x] 保留 `WorkerRouteSelectionResult`。
- [x] route 不存在返回 `NOT_FOUND`。
- [x] route 仅由过期 Worker 提供时返回 `NOT_FOUND`。
- [x] route 满载返回 `UNAVAILABLE`。
- [x] 同负载保持轮询。
- [x] 重复快照刷新 TTL。
- [x] accepted_revision 修复完成。

## Job 事件

- [x] WorkerBinding 先校验。
- [x] duplicate/terminal 在 Worker 有效性之前校验。
- [x] 过期 Worker 重复事件不导致 Job 失败。
- [x] 新事件来自过期 Worker时 Job 失败。
- [x] Worker 失效事件不更新 acceptedEventRevision。
- [x] 状态和 progress 原子校验更新。

## Standalone

- [x] 只迁移两个现有 Lambda。
- [x] GetTask 作为统一接口能力实现。
- [x] GetTask 默认不新增主动刷新行为。
- [x] StopAll 期间保持 JobEvent 回调。
- [x] Worker 线程退出后才解绑回调。
- [x] 最后一批终态事件不会丢失。

## 工程

- [x] `dcp_master` 构建通过。
- [x] `dcp_standalone` 构建通过。
- [x] Debug 和 Release 均通过。
- [x] 全部现有测试通过。
- [x] 全部新增测试通过。
- [x] 无新增编译警告。
- [x] 无 RouteJobCoordinator 残留。
- [x] CMake、README 和架构文档同步。
