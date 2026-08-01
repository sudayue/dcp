# DCP 目标源码结构与模块职责 V1.2

> **版本定位**：DCP 架构整改的目标结构基线
> **版本重点**：减少无价值抽象、减少单类目录、减少同一业务的平行状态模块
> **适用范围**：`common`、`master`、`worker`、`plugins`、`standalone` 源码结构与职责划分
> **代码基线**：Git `0c750a0a8df9c8c832294c0e595e83dd1dfc5085`

---

# 1. V1.2 核心结论

V1.2 不追求“类越多越清晰”，而采用：

```text
少目录
少抽象
少中间层
少重复状态
深模块
明确入口
明确状态权威
```

确定的关键决策：

```text
1. common 只保留基础设施和跨进程 Proto。
2. 各进程根目录只保留 Main.cpp 与 CMakeLists.txt。
3. Config 与 App 统一放入 App/。
4. Master 的 WorkerDirectory、WorkerRouter、WorkerLifecycle
   收敛为 WorkerService。
5. Master 到 Worker 的任务调用只保留
   WorkerTaskClient.h / WorkerTaskClient.cpp。
6. Standalone 不建立 LocalWorkerTaskClient，
   继续通过 localhost Worker RPC 调用。
7. Worker 到 Master 的注册、快照和 JobEvent 上报
   收敛为 MasterSession。
8. Worker Task 的容量、状态、执行与轮询
   收敛为 TaskService。
9. Worker Plugin 的健康检查并入 PluginService。
10. Plugin Process 的 RPC、容量、队列和执行记录
    收敛为 PluginRuntime。
11. Model/Host 不再建立 Package、Loader、Registry 多层。
12. ModelExecutor、HostExecutor 固定放入 Executor/。
```

---

# 2. 总体架构

```text
Client
  │
  ▼
Master
  │
  ▼
Worker
  │
  ▼
Plugin Process
```

Standalone：

```text
Client
  │
  ▼
Standalone Process
  ├── MasterApp
  ├── WorkerApp
  └── localhost RPC
```

进程间正式合同：

```text
Master ↔ Worker
    MasterWorker Proto

Worker ↔ Plugin Process
    WorkerPlugin Proto
```

约束：

> 进程间只共享 Proto；进程内业务类型归各自模块，不放入 common。

---

# 3. 完整目标源码结构

```text
src/
├── common/
│   ├── Config/
│   │   ├── YamlReader.h
│   │   └── YamlReader.cpp
│   │
│   ├── Identity/
│   │   ├── Uuid.h
│   │   └── Uuid.cpp
│   │
│   ├── Log/
│   │   ├── Log.h
│   │   ├── LogConfig.h
│   │   └── LogConfig.cpp
│   │
│   ├── Protocol/
│   │   ├── Common/
│   │   │   ├── operation_status.proto
│   │   │   └── plugin_descriptor.proto
│   │   │
│   │   ├── MasterWorker/
│   │   │   ├── worker_control.proto
│   │   │   └── worker_execution.proto
│   │   │
│   │   ├── WorkerPlugin/
│   │   │   ├── plugin_registration.proto
│   │   │   └── plugin_runtime.proto
│   │   ├── PluginDescriptorValidation.h
│   │   ├── PluginDescriptorValidation.cpp
│   │   ├── ProtocolValidation.h
│   │   ├── ProtocolValidation.cpp
│   │   ├── StructJson.h
│   │   └── StructJson.cpp
│   │
│   └── CMakeLists.txt
│
├── master/
│   ├── App/
│   │   ├── MasterConfig.h
│   │   ├── MasterConfig.cpp
│   │   ├── MasterApp.h
│   │   └── MasterApp.cpp
│   │
│   ├── Http/
│   │   ├── HttpGateway.h
│   │   └── HttpGateway.cpp
│   │
│   ├── Job/
│   │   ├── JobTypes.h
│   │   ├── JobRegistry.h
│   │   ├── JobRegistry.cpp
│   │   ├── JobService.h
│   │   └── JobService.cpp
│   │
│   ├── Worker/
│   │   ├── WorkerTypes.h
│   │   ├── WorkerService.h
│   │   ├── WorkerService.cpp
│   │   ├── WorkerReportRpc.h
│   │   ├── WorkerReportRpc.cpp
│   │   ├── WorkerTaskClient.h
│   │   └── WorkerTaskClient.cpp
│   │
│   ├── Runtime/
│   │   ├── RuntimeDb.h
│   │   └── RuntimeDb.cpp
│   │
│   ├── Protocol/
│   │   └── master_http.proto
│   │
│   ├── MasterMain.cpp
│   └── CMakeLists.txt
│
├── worker/
│   ├── App/
│   │   ├── WorkerConfig.h
│   │   ├── WorkerConfig.cpp
│   │   ├── WorkerApp.h
│   │   └── WorkerApp.cpp
│   │
│   ├── Master/
│   │   ├── MasterSession.h
│   │   └── MasterSession.cpp
│   │
│   ├── Plugin/
│   │   ├── PluginTypes.h
│   │   ├── PluginDirectory.h
│   │   ├── PluginDirectory.cpp
│   │   ├── PluginService.h
│   │   ├── PluginService.cpp
│   │   ├── PluginClient.h
│   │   ├── PluginClient.cpp
│   │   ├── PluginRegistrationRpc.h
│   │   └── PluginRegistrationRpc.cpp
│   │
│   ├── Task/
│   │   ├── TaskTypes.h
│   │   ├── TaskService.h
│   │   ├── TaskService.cpp
│   │   ├── TaskRpc.h
│   │   └── TaskRpc.cpp
│   │
│   ├── WorkerMain.cpp
│   └── CMakeLists.txt
│
├── plugins/
│   ├── Core/
│   │   ├── PluginTypes.h
│   │   ├── PluginProcessConfig.h
│   │   ├── PluginProcessConfig.cpp
│   │   ├── PluginExecutor.h
│   │   ├── PluginRuntime.h
│   │   ├── PluginRuntime.cpp
│   │   ├── RegistrationSession.h
│   │   └── RegistrationSession.cpp
│   │
│   ├── Identity/
│   │   ├── PluginIdentityResolver.h
│   │   └── PluginIdentityResolver.cpp
│   │
│   ├── Model/
│   │   ├── App/
│   │   │   ├── ModelHostApp.h
│   │   │   └── ModelHostApp.cpp
│   │   ├── Executor/
│   │   │   ├── ModelExecutor.h
│   │   │   └── ModelExecutor.cpp
│   │   ├── ModelHostMain.cpp
│   │   └── CMakeLists.txt
│   │
│   ├── Host/
│   │   ├── App/
│   │   │   ├── PluginHostApp.h
│   │   │   └── PluginHostApp.cpp
│   │   ├── Executor/
│   │   │   ├── HostExecutor.h
│   │   │   └── HostExecutor.cpp
│   │   ├── PluginHostMain.cpp
│   │   └── CMakeLists.txt
│   │
│   ├── IPlugin.h
│   ├── PluginConstants.h
│   ├── sdk/
│   │   └── DcpModelApi.h
│   └── CMakeLists.txt
│
├── standalone/
│   ├── App/
│   │   ├── StandaloneConfig.h
│   │   ├── StandaloneConfig.cpp
│   │   ├── StandaloneApp.h
│   │   └── StandaloneApp.cpp
│   │
│   ├── StandaloneMain.cpp
│   └── CMakeLists.txt
│
└── CMakeLists.txt
```

---

# 4. common 模块

## 4.1 定位

`common` 只承担：

```text
基础配置读取
UUID
日志
正式跨进程协议
```

禁止放入：

```text
WorkerSnapshot
PluginRuntimeView
TaskTypes
JobTypes
Callback
业务 Service
运行状态
```

## 4.2 Config

### `YamlReader`

负责：

```text
读取 YAML 节点
读取标量和数组
检查必需字段
生成基础解析错误
```

不负责：

```text
Master/Worker/Plugin 默认值
业务字段合法性
进程组件创建
```

## 4.3 Identity

### `Uuid`

只负责：

```text
生成 UUID
验证 UUID 字符串
```

业务模块自行决定 UUID 用于：

```text
Worker instance_id
Plugin instance_id
Job ID
Execution ID
```

## 4.4 Log

负责日志基础设施。

日志不是：

```text
Worker 状态权威
Plugin 状态权威
Task 状态权威
进程状态权威
```

## 4.5 Protocol

### `operation_status.proto`

定义 RPC 操作结果：

```text
code
message
```

### `plugin_descriptor.proto`

定义 Plugin 跨进程契约：

```text
plugin_id
plugin_type
contract_digest
Model 描述
Host capabilities
```

不包含：

```text
PID
Worker endpoint
lease
健康状态
运行状态
```

### `worker_control.proto`

Worker 主动调用 Master：

```text
RegisterWorker
UnregisterWorker
ReportWorkerSnapshot
ReportJobEvent
```

### `worker_execution.proto`

Master 调用 Worker：

```text
CalculateTask
StartTask
GetTask
```

### `plugin_registration.proto`

Plugin Process 主动调用 Worker：

```text
RegisterPlugin
RenewLease
UnregisterPlugin
```

### `plugin_runtime.proto`

Worker 调用 Plugin Process：

```text
Handshake
CalculateExecution
StartExecution
GetExecution
HealthCheck
```

---

# 5. Master 模块

Master 负责：

```text
北向 HTTP
Job 生命周期
Worker 集群状态
Worker 选择
调用 Worker Task RPC
本机运维状态投影
```

Master 不负责：

```text
启动 Worker
启动 Plugin
执行 Plugin
读取 Plugin 包
解析 Plugin 静态身份
```

---

# 6. Master App

## 6.1 `MasterConfig`

定义 Master 强类型配置：

```cpp
struct MasterConfig
{
    HttpOptions http;
    WorkerOptions workers;
    WorkerTaskClientOptions workerClient;
    JobOptions jobs;
    RuntimeDbOptions runtimeDb;
};
```

负责：

```text
读取 YAML
应用默认值
CLI 覆盖
配置合法性检查
```

## 6.2 `MasterApp`

持有：

```text
RuntimeDb
JobRegistry
WorkerTaskClient
WorkerService
JobService
WorkerReportRpc
HttpGateway
```

职责：

```text
组件构造
组件依赖组装
启动顺序
停止顺序
顶层生命周期
```

不实现具体 Worker 选择或 Job 状态逻辑。

## 6.3 `MasterMain.cpp`

只做：

```text
解析参数
加载 MasterConfig
构造 MasterApp
运行
捕获顶层异常
```

---

# 7. Master Http

## `HttpGateway`

北向 HTTP 协议适配器。

负责：

```text
解析 HTTP
JSON 转内部 Command
调用 JobService
内部 Result 转 JSON
映射 HTTP 状态码
```

不负责：

```text
保存 Job
选择 Worker
直接调用 Worker RPC
维护 Worker 状态
写 RuntimeDb
```

---

# 8. Master Job

## 8.1 `JobTypes.h`

定义 Master 内部 Job 类型：

```cpp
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
    JobState state;
    std::uint32_t progress;
    std::string resultJson;
    std::string errorMessage;
    std::uint64_t revision;
};
```

禁止依赖 Proto Job 类型。

## 8.2 `JobRegistry`

Job 内存状态唯一权威。

负责：

```text
创建 Job
绑定 WorkerSession
更新状态和进度
处理 revision
应用 WorkerJobEvent
查询 Job
失败指定 Worker 会话的未完成 Job
```

不负责：

```text
选择 Worker
调用 Worker
HTTP
持久化数据库
```

## 8.3 `JobService`

Job 业务入口。

负责：

```text
同步计算
异步任务创建
调用 WorkerService 选择 Worker
调用 WorkerTaskClient
区分确定失败与 Start 不确定结果
在私有有界队列中对同 WorkerSession/jobId 幂等对账
查询 Job
生命周期启动和停止
```

依赖：

```text
JobRegistry
WorkerService
WorkerTaskClient
```

Job 的状态仍只保存在 `JobRegistry`；JobService 的对账队列只保存待重试命令和退避时间，不得成为第二份 Job 状态。

---

# 9. Master Worker

## 9.1 `WorkerTypes.h`

统一定义 Master 内部 Worker 类型：

```cpp
struct WorkerSession
{
    std::string endpoint;
    std::string instanceId;
};

struct WorkerRegistration
{
    WorkerSession session;
    std::uint32_t maxTasks;
};

enum class WorkerState
{
    kOnline,
    kOffline,
};

struct PluginView
{
    std::int64_t pluginId;
    PluginKind kind;
    std::string instanceId;
    std::string endpoint;
    std::int64_t processId;
    std::string contractDigest;
};

struct WorkerSnapshot
{
    WorkerSession session;
    std::uint64_t revision;
    std::uint32_t activeTasks;
    std::uint32_t maxTasks;
    std::vector<PluginView> plugins;
};

struct WorkerView;
struct CalculateCommand;
struct CalculateResult;
struct StartTaskCommand;
struct StartTaskResult;
struct QueryTaskCommand;
struct QueryTaskResult;
```

`WorkerSession` 同时承担：

```text
Worker 当前进程身份
Job 固定 Worker 目标
RPC fencing
旧会话隔离
```

不再建立：

```text
WorkerSession.h
WorkerDispatchTarget
```

## 9.2 `WorkerService`

Master 当前 Worker 集群状态唯一权威。

合并旧职责：

```text
WorkerDirectory
WorkerRouter
WorkerLifecycle
WorkerSessionInvalidator
```

负责：

```text
Worker 注册
endpoint 旧会话替换
Worker 注销
完整 Snapshot 更新
revision 校验
last_seen 和过期
Plugin 运行视图
按 route 选择 Worker
Worker 失效时结束关联 Job
更新 RuntimeDb 投影
列出 Worker
```

最终建议接口如下。F07 尚未引入 RuntimeDb，使用仅含 `options + jobs` 的两参数构造；F08 原子替换为下列三参数构造，不保留重载。

```cpp
class WorkerService
{
public:
    WorkerService(
        WorkerOptions options,
        JobRegistry& jobs,
        RuntimeDb& runtimeDb);

    bool Start();
    void Stop();

    RegisterWorkerResult Register(
        const WorkerRegistration& registration);

    bool Unregister(
        const WorkerSession& session);

    bool ApplySnapshot(
        const WorkerSnapshot& snapshot);

    std::optional<WorkerSession> Select(
        std::string_view routeKey);

    std::optional<WorkerView> Find(
        const WorkerSession& session) const;

    std::vector<WorkerView> List() const;
};
```

内部拥有：

```text
Worker 状态表
route 候选索引
负载选择游标
过期检查线程
```

不再保留独立的：

```text
WorkerDirectory
WorkerRouter
WorkerLifecycle
WorkerSessionInvalidator
ModelIndex
PluginAvailabilityView
```

## 9.3 `WorkerReportRpc`

Master 上接收 Worker 主动请求的 RPC 服务端。

处理：

```text
RegisterWorker
UnregisterWorker
ReportWorkerSnapshot
ReportJobEvent
```

负责：

```text
Proto 基础校验
Proto 转内部类型
调用 WorkerService
调用 JobRegistry
内部结果转 Proto
```

不保存 Worker 状态。

不再叫 `WorkerControlGateway`：

```text
Control 容易理解为 Master 控制 Worker
Gateway 容易与北向 HTTP 混淆
```

## 9.4 `WorkerTaskClient`

Master 调用 Worker Task RPC 的唯一具体客户端。

文件固定：

```text
WorkerTaskClient.h
WorkerTaskClient.cpp
```

不建立：

```text
WorkerExecutionPort
WorkerExecutor
RpcWorkerTaskClient
LocalWorkerTaskClient
WorkerChannelPool
```

接口：

```cpp
class WorkerTaskClient
{
public:
    explicit WorkerTaskClient(
        WorkerTaskClientOptions options);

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
    brpc::Channel& GetChannel(
        std::string_view endpoint);
};
```

负责：

```text
Master 内部类型转 Proto
Worker Task RPC 调用
Proto 转 Master 内部结果
Channel 缓存
超时、连接错误和 instance mismatch 映射
Start 在无法证明请求未执行时映射为 kIndeterminate
```

Standalone 同样通过该类调用 localhost Worker RPC。

---

# 10. Master Runtime

## `RuntimeDb`

路径：

```text
/run/dcp/plugin_runtime.db
```

定位：

> Master/Standalone 当前内存状态的本机运维投影。

负责：

```text
创建临时数据库
owner_pid、mode、ready
Worker ONLINE/OFFLINE
Plugin RUNNING/UNKNOWN
按 Worker 完整替换 Plugin 投影
```

不负责：

```text
路由
Worker 选择
任务执行
状态恢复
历史审计
```

数据方向：

```text
WorkerService → RuntimeDb → dcpctl
```

禁止：

```text
RuntimeDb → WorkerService
```

---

# 11. Worker 模块

Worker 负责：

```text
向 Master 注册和上报
接收 Master Task RPC
管理本机 Plugin 注册
选择 Plugin
调用 Plugin Process
维护 Worker Task 生命周期
```

---

# 12. Worker App

## 12.1 `WorkerConfig`

定义：

```text
Worker endpoint
Master endpoint
最大任务并发
Plugin 注册规则
Plugin 租约
健康检查
Snapshot 周期
JobEvent 重试
RPC 超时
```

## 12.2 `WorkerApp`

持有：

```text
PluginDirectory
PluginClient
PluginService
PluginRegistrationRpc
TaskService
TaskRpc
MasterSession
```

负责启动和停止顺序。

启动：

```text
创建 Plugin 模块
创建 Task 模块
启动 Worker RPC
启动 MasterSession
向 Master 注册
ready=true
```

停止：

```text
ready=false
停止 TaskRpc
停止 PluginRegistrationRpc
停止 Snapshot 上报
TaskService 收敛任务
MasterSession flush JobEvent
向 Master 注销
停止 PluginService
```

---

# 13. Worker Master

## `MasterSession`

表示 Worker 与 Master 之间的完整运行会话。

合并：

```text
MasterControlClient
MasterControlReporter
SnapshotReporter
JobEventDispatcher
JobEventReporter
```

负责：

```text
生成 Worker instance_id
RegisterWorker
定期 ReportWorkerSnapshot
接收和排队 TaskEvent
失败重试
按 revision 上报 JobEvent
停止前 flush
UnregisterWorker
```

建议接口：

```cpp
class MasterSession
{
public:
    MasterSession(
        MasterSessionOptions options,
        PluginService& plugins,
        TaskService& tasks);

    bool Start();
    void Publish(const TaskEvent& event);
    void Stop();

    const std::string& InstanceId() const;
};
```

内部私有实现：

```text
brpc Channel
Snapshot 上报线程
JobEvent 队列
JobEvent 上报线程
Snapshot revision
```

---

# 14. Worker Plugin

## 14.1 `PluginTypes.h`

定义 Worker 内部 Plugin 类型：

```text
PluginDescriptor
RegisterPluginCommand
PluginInstance
PluginLeaseToken
PluginTarget
PluginProjection
PluginRemoved
PluginRemovalReason
```

## 14.2 `PluginDirectory`

Worker 当前 Plugin 实例与路由状态唯一权威。

当前基线中的 `PluginRuntimeStore` 必须在 F04 将状态迁入本模块后删除，不得作为内部或兼容双轨保留。

保存：

```text
instance_id → PluginInstance
endpoint → instance_id
routeKey → instance_id 集合
plugin_id → routeKey
```

负责：

```text
注册
续租
注销
租约过期
健康失败计数
多实例选择
条件驱逐
捕获 Projection
```

不负责：

```text
RPC
线程
回调
调用 Plugin
Master 上报
```

## 14.3 `PluginClient`

Worker 调用 Plugin Process 的具体 RPC 客户端。

负责：

```text
Channel 缓存
Handshake
CalculateExecution
StartExecution
GetExecution
HealthCheck
内部类型和 Proto 转换
```

不选择 Plugin 实例。

## 14.4 `PluginService`

Worker Plugin 业务入口。

组合：

```text
PluginDirectory
PluginClient
健康检查线程
```

负责：

```text
注册业务编排
续租
注销
路由选择
同步计算
异步启动
异步查询
健康探测
失败驱逐
捕获 Projection
生命周期
```

建议接口：

```cpp
class PluginService
{
public:
    bool Start();
    void Stop();

    RegisterResult Register(
        const RegisterPluginCommand& command);

    bool Renew(std::string_view instanceId);
    bool Unregister(std::string_view instanceId);

    std::optional<PluginTarget> Select(
        std::string_view routeKey);

    PluginCalculationResult Calculate(
        std::string_view routeKey,
        std::string_view payloadJson);

    PluginStartResult StartExecution(
        const PluginTarget& target,
        std::string_view jobId,
        std::string_view payloadJson);

    PluginQueryResult GetExecution(
        const PluginTarget& target,
        std::string_view jobId);

    PluginProjection CaptureProjection();
};
```

不再拆：

```text
PluginHealthMonitor
PluginManager
PluginRegistry
PluginSnapshotBuilder
PluginRegistrationService
PluginRegistrationValidator
```

## 14.5 `PluginRegistrationRpc`

Worker 上接收 Plugin Process 注册的 RPC 适配器。

负责：

```text
Proto 格式校验
endpoint allowlist
反向 Handshake
Proto 转 RegisterPluginCommand
调用 PluginService
结果转 Proto
```

不保存状态。

---

# 15. Worker Task

## 15.1 `TaskTypes.h`

定义 Worker 内部任务类型：

```text
TaskState
CalculateTaskCommand
StartTaskCommand
QueryTaskCommand
TaskBinding
TaskResult
TaskEvent
TaskLoad
```

禁止依赖 Proto。

## 15.2 `TaskService`

Worker Task 状态、容量和执行的唯一业务模块。

合并：

```text
TaskCapacity
TaskCoordinator
TaskExecutor
```

负责：

```text
任务容量
RAII permit
same-job single-flight
PluginTarget 选择与固定
同步计算
异步启动
异步轮询
TaskBinding
Job revision
终态事件
Worker 停止收敛
```

建议接口：

```cpp
class TaskService
{
public:
    TaskService(
        TaskOptions options,
        PluginService& plugins,
        TaskEventHandler eventHandler);

    bool Start();
    void Stop();

    CalculateTaskResult Calculate(
        const CalculateTaskCommand& command);

    StartTaskResult StartTask(
        const StartTaskCommand& command);

    QueryTaskResult QueryTask(
        const QueryTaskCommand& command);

    TaskLoad CurrentLoad() const;
};
```

必须保证：

```text
容量异常安全
Select 异常不遗留 dispatching
Start 异常产生失败终态
Query 异常不终止轮询线程
Stop 为每个未终态任务发布一次 FAILED
同一 Job 并发启动只执行一次
```

## 15.3 `TaskRpc`

Worker 上接收 Master Task 请求的 RPC 适配器。

负责：

```text
Ready Gate
Proto 校验
Proto 转 Task Command
调用 TaskService
结果转 Proto
```

不保存 Task，不直接调用 Plugin。

---

# 16. Plugins 模块

Plugin Process 负责：

```text
读取插件包
解析稳定 plugin_id
加载动态库
启动 Runtime RPC
执行同步/异步计算
向 Worker 注册和续租
```

保留两个二进制：

```text
dcp_model_host
dcp_plugin_host
```

不合并二进制。

---

# 17. Plugins Core

## 17.1 `PluginTypes.h`

定义 Plugin Process 内部类型：

```text
PluginKind
PluginIdentity
PluginDescriptor
PluginExecuteResult
ExecutionRecord
```

## 17.2 `PluginProcessConfig`

ModelHost 和 PluginHost 共用配置：

```text
package_dir
listen_endpoint
advertise_endpoint
worker_endpoint
plugin.db
protocol_version
max_running
max_queued
worker_threads
lease_ttl
renew_interval
```

不保存：

```text
plugin_id
instance_id
PID
status
restart_count
```

## 17.3 `PluginExecutor`

Model 与 Host 存在两个真实实现，因此保留接口：

```cpp
class PluginExecutor
{
public:
    virtual ~PluginExecutor() = default;

    virtual const PluginDescriptor& Descriptor() const = 0;

    virtual PluginExecuteResult Execute(
        std::string_view payloadJson) = 0;

    virtual bool Healthy(
        std::string& errorMessage) const = 0;
};
```

实现：

```text
ModelExecutor
HostExecutor
```

## 17.4 `PluginRuntime`

Plugin Process 执行与 RPC 的统一深模块。

合并：

```text
RuntimeService
ExecutionScheduler
ExecutionStore
PluginResultJson
```

内部拥有：

```text
同步/异步统一容量
FIFO 队列
工作线程
Execution 记录
结果预算
Runtime RPC Service
停止状态
```

负责：

```text
Handshake
CalculateExecution
StartExecution
GetExecution
HealthCheck
任务准入
排队
执行
查询
停止收敛
```

建议接口：

```cpp
class PluginRuntime
{
public:
    PluginRuntime(
        PluginRuntimeOptions options,
        PluginExecutor& executor);

    bool Start(brpc::Server& server);
    void Stop();
};
```

内部辅助类型只放在 `.cpp`：

```text
Scheduler
ExecutionTable
QueueItem
RuntimeRpc
```

不再公开为独立模块。

## 17.5 `RegistrationSession`

Plugin Process 与 Worker 的注册会话。

负责：

```text
生成 Plugin instance_id
读取 getpid()
RegisterPlugin
定时 RenewLease
失败重试
关闭时 UnregisterPlugin
```

不负责：

```text
进程重启
动态端口
修改 plugin.db
执行任务
```

---

# 18. Plugins Identity

## `PluginIdentityResolver`

从 `plugin.db` 查询稳定身份：

```text
type + name + package_version
    → plugin_id / enabled
```

只提供：

```cpp
IdentityResolveResult Resolve(
    PluginKind kind,
    std::string_view name,
    std::string_view packageVersion);
```

不提供：

```text
List
Insert
Update
RuntimeStatus
Route
CacheManager
```

删除：

```text
PluginCatalog
ModelRegistry
HostRegistry
```

---

# 19. Plugins Model

```text
plugins/Model/
├── App/
│   ├── ModelHostApp.h
│   └── ModelHostApp.cpp
├── Executor/
│   ├── ModelExecutor.h
│   └── ModelExecutor.cpp
├── ModelHostMain.cpp
└── CMakeLists.txt
```

## 19.1 `ModelHostApp`

组装：

```text
PluginProcessConfig
PluginIdentityResolver
ModelExecutor
PluginRuntime
RegistrationSession
```

负责启动和停止顺序。

## 19.2 `Executor/ModelExecutor`

统一承担：

```text
读取 model_info.json
校验模型包目录
读取名称与 package_version
解析动态库路径
调用 PluginIdentityResolver
加载模型动态库
校验 Model ABI
创建模型实例
构造 PluginDescriptor
执行模型计算
健康检查
释放实例和动态库
```

不再拆：

```text
ModelPackage
ModelPackageParser
ModelManifest
ModelLoader
ModelRegistry
```

建议接口：

```cpp
class ModelExecutor final : public PluginExecutor
{
public:
    static std::unique_ptr<ModelExecutor> Load(
        const std::filesystem::path& packageDir,
        PluginIdentityResolver& identities,
        std::string& error);

    const PluginDescriptor& Descriptor() const override;

    PluginExecuteResult Execute(
        std::string_view payloadJson) override;

    bool Healthy(
        std::string& errorMessage) const override;
};
```

动态库句柄和函数指针放在 `ModelExecutor.cpp` 私有实现。

## 19.3 `ModelHostMain.cpp`

只负责：

```text
加载配置
构造 ModelHostApp
运行
```

---

# 20. Plugins Host

```text
plugins/Host/
├── App/
│   ├── PluginHostApp.h
│   └── PluginHostApp.cpp
├── Executor/
│   ├── HostExecutor.h
│   └── HostExecutor.cpp
├── PluginHostMain.cpp
└── CMakeLists.txt
```

## 20.1 `PluginHostApp`

组装：

```text
PluginProcessConfig
PluginIdentityResolver
HostExecutor
PluginRuntime
RegistrationSession
```

## 20.2 `Executor/HostExecutor`

统一承担：

```text
读取 plugin.yaml
校验插件包目录
读取名称、版本和 capabilities
解析动态库路径
调用 PluginIdentityResolver
加载 IPlugin 动态库
校验 Host ABI
创建 IPlugin 实例
构造 PluginDescriptor
执行 capability
健康检查
释放实例和动态库
```

不再拆：

```text
PluginPackage
PluginManifestLoader
PluginLoader
HostRegistry
```

建议接口：

```cpp
class HostExecutor final : public PluginExecutor
{
public:
    static std::unique_ptr<HostExecutor> Load(
        const std::filesystem::path& packageDir,
        PluginIdentityResolver& identities,
        std::string& error);

    const PluginDescriptor& Descriptor() const override;

    PluginExecuteResult Execute(
        std::string_view payloadJson) override;

    bool Healthy(
        std::string& errorMessage) const override;
};
```

## 20.3 `PluginHostMain.cpp`

只负责：

```text
加载配置
构造 PluginHostApp
运行
```

---

# 21. Standalone 模块

```text
src/standalone/
├── App/
│   ├── StandaloneConfig.h
│   ├── StandaloneConfig.cpp
│   ├── StandaloneApp.h
│   └── StandaloneApp.cpp
├── StandaloneMain.cpp
└── CMakeLists.txt
```

## 21.1 `StandaloneConfig`

组合：

```text
MasterConfig
WorkerConfig
本机 endpoint
Standalone 运行路径
```

不复制 Master/Worker 默认值。

## 21.2 `StandaloneApp`

同进程启动：

```text
WorkerApp
MasterApp
```

Master 仍通过：

```text
WorkerTaskClient
    → localhost Worker Task RPC
```

调用 Worker。

不建立：

```text
LocalWorkerTaskClient
StandaloneWorkerExecution
Standalone 专用任务接口
```

## 21.3 `StandaloneMain.cpp`

只负责：

```text
加载 StandaloneConfig
构造 StandaloneApp
运行
```

---

# 22. 主要调用链

## 22.1 Worker 注册 Master

```text
WorkerApp
  → MasterSession.Start
      → RegisterWorker RPC
          → WorkerReportRpc
              → WorkerService.Register
```

## 22.2 Worker Snapshot 上报

```text
MasterSession
  → PluginService.CaptureProjection
  → TaskService.CurrentLoad
  → ReportWorkerSnapshot RPC
      → WorkerReportRpc
          → WorkerService.ApplySnapshot
              → RuntimeDb
```

## 22.3 Plugin 注册 Worker

```text
RegistrationSession
  → RegisterPlugin RPC
      → PluginRegistrationRpc
          → PluginService.Register
              → PluginDirectory.Register
```

## 22.4 同步计算

```text
HttpGateway
  → JobService
      → WorkerService.Select
      → WorkerTaskClient.Calculate
          → TaskRpc
              → TaskService.Calculate
                  → PluginService.Calculate
                      → PluginClient
                          → PluginRuntime
                              → PluginExecutor
```

## 22.5 异步任务

```text
HttpGateway
  → JobService.Start
      → JobRegistry.Create
      → WorkerService.Select
      → WorkerTaskClient.Start
          → TaskRpc
              → TaskService.StartTask
                  → PluginService.StartExecution
```

异步结果：

```text
TaskService 轮询
  → PluginService.GetExecution
  → MasterSession.Publish
      → ReportJobEvent RPC
          → WorkerReportRpc
              → JobRegistry.ApplyEvent
```

---

# 23. 状态权威

| 状态 | 唯一权威 |
|---|---|
| Plugin 静态身份 | `plugin.db` |
| Worker 本机 Plugin 实例 | `PluginDirectory` |
| Worker Task | `TaskService` |
| Master Worker 集群 | `WorkerService` |
| Master Job | `JobRegistry` |
| Plugin Process Execution | `PluginRuntime` |
| 本机运维查询 | `RuntimeDb` |
| 进程事实 | systemd 或精确 PID |

禁止同一状态在多个模块中分别维护。

---

# 24. 删除与替换

| 旧设计 | V1.2 |
|---|---|
| `WorkerDirectory` | 合入 `WorkerService` |
| `WorkerRouter` | 合入 `WorkerService` |
| `WorkerLifecycle` | 合入 `WorkerService` |
| `WorkerSessionInvalidator` | 合入 `WorkerService` |
| `WorkerControlGateway` | `WorkerReportRpc` |
| `WorkerExecutionPort` | 删除 |
| `RpcWorkerTaskClient` | 合入 `WorkerTaskClient` |
| `LocalWorkerTaskClient` | 删除 |
| `WorkerChannelPool` | 合入 `WorkerTaskClient.cpp` |
| `MasterControlClient` | 合入 `MasterSession` |
| `SnapshotReporter` | 合入 `MasterSession` |
| `JobEventReporter` | 合入 `MasterSession` |
| `PluginRegistry` | `PluginDirectory` |
| `PluginManager` | `PluginService` |
| `PluginRuntimeStore` | 状态合入 `PluginDirectory` 后删除 |
| `PluginHealthMonitor` | 合入 `PluginService` |
| `PluginSnapshotBuilder` | 删除 |
| `TaskCapacity` | 合入 `TaskService` |
| `TaskCoordinator` | 合入 `TaskService` |
| `TaskExecutor` | 合入 `TaskService` |
| `RuntimeService` | 合入 `PluginRuntime` |
| `ExecutionScheduler` | `PluginRuntime.cpp` 私有实现 |
| `ExecutionStore` | `PluginRuntime.cpp` 私有实现 |
| `ModelPackage` | 合入 `ModelExecutor` |
| `ModelPackageParser` | 合入 `ModelExecutor` |
| `ModelLoader` | 合入 `ModelExecutor` |
| `PluginPackage` | 合入 `HostExecutor` |
| `PluginManifestLoader` | 合入 `HostExecutor` |
| `PluginLoader` | 合入 `HostExecutor` |
| `ModelRegistry` | `PluginIdentityResolver` |
| `HostRegistry` | `PluginIdentityResolver` |

---

# 25. 模块依赖规则

允许：

```text
master/App
  → master/Http
  → master/Job
  → master/Worker
  → master/Runtime

worker/App
  → worker/Master
  → worker/Plugin
  → worker/Task

plugins/Model
  → plugins/Core
  → plugins/Identity

plugins/Host
  → plugins/Core
  → plugins/Identity

standalone
  → master
  → worker
```

禁止：

```text
common 依赖 master/worker/plugins
Master Core 依赖 Worker 具体实现
Worker Core 依赖 Master 具体实现
WorkerService 从 RuntimeDb 读取业务状态
PluginDirectory 调用 TaskService
TaskService 直接操作 PluginDirectory
PluginRuntime 读取 plugin.db
Shell 解析 Plugin 包或 Plugin 状态
```

---

# 26. V1.2 最终模块清单

```text
Master
    MasterApp
    HttpGateway
    JobRegistry
    JobService
    WorkerService
    WorkerReportRpc
    WorkerTaskClient
    RuntimeDb

Worker
    WorkerApp
    MasterSession
    PluginDirectory
    PluginService
    PluginClient
    PluginRegistrationRpc
    TaskService
    TaskRpc

Plugin Process
    PluginIdentityResolver
    PluginRuntime
    RegistrationSession
    ModelExecutor
    HostExecutor
    ModelHostApp
    PluginHostApp

Standalone
    StandaloneApp
```

每个保留模块都必须满足：

```text
有明确业务状态或完整用例
无法被相邻模块简单替代
职责边界能够一句话说明
没有同义平行实现
没有为未来预留的抽象
```


---

# 27. V1.2 执行版补充约束

## 27.1 `common/Protocol` 支撑代码

以下现有文件属于协议边界支撑，可继续保留：

```text
common/Protocol/ProtocolValidation.h/.cpp
common/Protocol/PluginDescriptorValidation.h/.cpp
common/Protocol/StructJson.h/.cpp
```

它们只允许承担：

```text
Proto 字段格式校验
PluginDescriptor 语义校验
route_key 规范生成
protobuf Struct 与 JSON 转换
```

禁止把 Master、Worker、Plugin Process 的内部业务状态放入这些文件。

## 27.2 Master 北向 Proto

以下文件继续保留：

```text
master/Protocol/master_http.proto
```

它是 Master 北向 HTTP/BRPC 适配层的协议合同，不移动到 `common`，因为只有 Master 使用。

## 27.3 README 和 CMakeLists

各一级业务模块允许保留：

```text
README.md
CMakeLists.txt
```

README 必须描述当前 V1.2 结构，不得继续引用已删除的 Manager、Registry、Port、Supervisor 或旧脚本。

## 27.4 V1.2 的“合并”含义

合并是职责收敛，不等于把所有代码塞入一个巨型函数。

允许在 `.cpp` 中使用私有实现：

```text
匿名命名空间辅助函数
私有嵌套结构
PImpl
局部 RAII 类型
```

不允许把这些实现再次公开成新的业务模块或头文件。

## 27.5 源文件规模约束

以下是审查阈值，不是机械拆分类的理由：

```text
头文件超过 350 行：必须说明公开接口是否过多
实现文件超过 1200 行：必须说明是否存在两个独立状态权威
单个函数超过 120 行：必须拆分私有函数
```

只能拆私有实现，不得未经设计变更新增公开类或目录。
