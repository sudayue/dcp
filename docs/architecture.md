# DCP 系统架构

## 进程与职责

DCP 使用 Master + Worker + Plugin Process 三层架构：

| 进程 | 职责 |
|---|---|
| Master | 接收北向 HTTP 请求，维护外部 Job 投影，按 `route_key` 选择 Worker |
| Worker | 接收插件注册，反向 Handshake，维护租约与实例路由，协调同步和异步执行 |
| Plugin Process | 实现 `PluginRuntimeService`，封装算法并主动注册、续租和注销 |
| Standalone | 同进程组合 Master 路由核心、PluginManager 与 TaskExecutor，插件仍是外部进程 |

Worker 不扫描、解压或拉起插件进程；插件由 systemd、Kubernetes 或部署脚本管理。

```mermaid
flowchart LR
    Client -->|route_key + JSON| Master
    Master -->|StartTask / CalculateTask| WorkerA[Worker A]
    Master -->|StartTask / CalculateTask| WorkerB[Worker B]
    WorkerA -->|StartExecution / CalculateExecution| PluginX[Plugin X]
    WorkerB -->|StartExecution / CalculateExecution| PluginY[Plugin Y]
    PluginX -->|注册 / 续租 / 注销| WorkerA
    PluginY -->|注册 / 续租 / 注销| WorkerB
    WorkerA -->|完整能力快照与 Job 事件| Master
    WorkerB -->|完整能力快照与 Job 事件| Master
```

## 身份、路由与租约

- `route_key` 是外部可见的逻辑能力标识，也是新执行链唯一的调度键。
- `plugin_id` 是插件包的持久身份，用于注册时核对和模型目录展示，不承担逻辑能力路由。
- `instance_id` 标识一次插件进程启动。同一 `plugin_id` 可同时存在多个实例。
- 注册与 Worker 快照复用 `plugin_descriptor.proto`：`PluginDescriptor` 通过 `PluginType` 和 `oneof detail`
  表达 Model 的单算法或 Host 的多能力，模型展示 JSON 不进入身份描述符。
- 插件使用 `route_key + instance_id` 主动续租；协议不使用 `generation` 或 `lease_token`。
- 注册写入路由前，Worker 反连插件执行 Handshake，严格核对 `route_key`、`instance_id`、协议版本及元数据摘要。
- Worker 的周期性 `HealthCheck` 是租约之外的故障加速探测；健康成功不会延长租约，续租仍由插件主动完成。

旧同步 HTTP 入口的顶层 `id` 只在 Master HTTP Adapter 中解释为 `plugin_id`，并通过实时模型索引转换为
`route_key`。转换后的同步执行进入 `WorkerRouter`；异步执行进入 `JobManager`。内部 Proto 无滚动兼容要求，
发布时必须协调升级 Master、Worker 和插件。

## 同步与异步执行

- 同步计算：Master 选择 Worker 后调用 `CalculateTask`；Worker 选择固定插件实例并调用 `CalculateExecution`，
  响应直接返回 `google.protobuf.Struct`，不创建 Job。
- 异步任务：Master 创建 Job 投影并固定 Worker；Worker 创建 Task 并固定插件实例；Plugin 保存 Execution 状态。
  Plugin 状态由 Worker 轮询，Worker 再以单调事件修订号上报 Master。
- Worker 失联、实例替换或快照过期时，Master 将绑定到该 Worker 的未完成 Job 标记为失败，不跨 Worker 重放。

## Worker 快照

Worker 周期性上报完整快照，包括 `worker_instance_id`、单调 `revision`、支持的 `route_key`、任务负载及
`PluginInstanceSnapshot`。实例快照嵌入共享 `PluginDescriptor`，并单独携带 endpoint、版本、实例身份和展示字段。
Master 对重复 revision 幂等处理，拒绝旧 revision；Worker 实例变化时原子替换旧会话。过期快照不参与调度。
Worker 由 Directory 在单一来源锁内原子维护过期租约并捕获 live routes，再由 `PluginSnapshotBuilder`
基于该不可变捕获生成插件投影，不读取 SQLite 诊断投影。

SQLite 只保存旧 HTTP 展示所需的投影元数据，不能恢复实时路由。实时可执行性以 Worker 内未过期的插件租约为准，
Master 调度拓扑以 `WorkerDirectory` 中未过期的完整快照为准。

## 插件实现模式

1. ModelHost：`dcp_model_host` 加载 `model_info.json + lib/*.so`，模型动态库使用纯 C ABI v1。
2. PluginHost：`dcp_plugin_host` 加载 `plugin.yaml + IPlugin .so`，从 `plugin.db` 解析正数 Host 身份并使用
   `host/<plugin_id>` 注册；C++ 对象 ABI 仅支持相同工具链。

两种插件都运行在独立进程，限制执行并发、等待队列、请求载荷和结果大小。RPC 超时不能安全取消已进入第三方
本地代码的线程；永久阻塞由进程监督器探测并重启。

## 可观测性

brpc `/vars` 暴露注册、续租、Handshake、健康探测、驱逐、快照、队列和执行指标。结构化日志应带入适用的
`job_id`、`route_key`、`plugin_id`、`instance_id`、`worker_instance_id`、`revision` 和错误码；禁止记录完整
业务载荷。

---

## 源码模块与调用链

### 构建目标

| 目录 | 目标 | 说明 |
|---|---|---|
| `src/common` | `dcp_protocol`、`dcp_config`、`dcp_log` 等 | 公共 Proto、无业务语义的 YAML 读取和日志 |
| `src/master` | `dcp_master_core` / `dcp_master` | HTTP Adapter、Worker 目录、作业投影与路由 |
| `src/worker` | `dcp_worker_core` / `dcp_worker` | 插件注册、租约、任务协调和执行转发 |
| `src/standalone` | `dcp_standalone_core` / `dcp_standalone` | 进程内组合 Master 路由核心、PluginManager 与 TaskExecutor |
| `src/plugins/Registration` | `dcp_plugin_registration` | 注册、续租、重注册和条件注销会话 |
| `src/plugins/ModelHost` | `dcp_model_host` | C ABI 模型加载和 Plugin Runtime 宿主 |
| `src/plugins/Host` | `dcp_plugin_host` | IPlugin 动态库宿主 |

### 核心模块

| 模块 | 路径 | 隐藏的复杂性 |
|---|---|---|
| JobManager | `master/Job/JobManager.*` | 异步 Job 创建、固定 Worker 分发、刷新和失联收敛 |
| JobRegistry | `master/Job/JobRegistry.*` | 事件修订、状态迁移、终态保护和并发投影 |
| WorkerRouter | `master/Worker/WorkerRouter.*` | route_key 选择和固定 Worker 调用 |
| WorkerClient | `master/Worker/WorkerClient.*` | 远程 Worker RPC、超时和错误映射 |
| WorkerDirectory | `master/Worker/WorkerDirectory.*` | 实例替换、快照 revision/TTL、负载选择和能力查询 |
| WorkerChannelPool | `master/Scheduler/WorkerChannelPool.*` | Worker endpoint 直连 Channel 缓存 |
| PluginDirectory | `worker/Plugin/Directory/PluginDirectory.*` | 实时索引、租约、副本选择、健康状态和 generation |
| PluginRegistrationService | `worker/Plugin/Registration/PluginRegistrationService.*` | 注册协议适配、端点策略、反向 Handshake 和续租协调 |
| PluginClient | `worker/Plugin/Client/PluginClient.*` | 对已选定实例发起 Runtime RPC |
| PluginChannelPool | `worker/Plugin/Client/PluginChannelPool.*` | 精确实例 Channel 缓存和失效 |
| PluginHealthMonitor | `worker/Plugin/Health/PluginHealthMonitor.*` | 有限并发健康循环和 Directory 状态反馈 |
| PluginRuntimeStore | `worker/Plugin/Store/PluginRuntimeStore.*` | 非权威 SQLite 诊断投影、错误与失败指标 |
| PluginSnapshotBuilder | `worker/Plugin/Snapshot/PluginSnapshotBuilder.*` | 从实时 Directory 的一次捕获构建 Worker 插件投影 |
| PluginManager | `worker/Plugin/PluginManager.*` | Plugin 子组件所有权、生命周期、失效事务和统一 Runtime 调用入口 |
| TaskCapacity | `worker/Task/TaskCapacity.*` | 同步/异步执行共享 Permit 与一致负载快照 |
| TaskCoordinator | `worker/Task/TaskCoordinator.*` | 固定插件实例、任务状态机、有界保留和有限并发轮询 |
| TaskExecutor | `worker/Task/TaskExecutor.*` | 借用 PluginManager，组合容量、同步调用与异步任务协调 |
| TaskService | `worker/Task/TaskService.*` | Worker 实例校验和任务 RPC 协议映射的无状态 Adapter |
| MasterControlClient | `worker/Control/MasterControlClient.*` | Worker 到 Master 的控制面 RPC Adapter |
| SnapshotState | `worker/Control/SnapshotState.*` | 插件能力与负载的一致性物化快照 |
| SnapshotReporter | `worker/Control/SnapshotReporter.*` | 心跳、退避、条件恢复注册和快照重放 |
| JobEventDispatcher | `worker/Control/JobEventDispatcher.*` | 有界、非阻塞、终态优先的 JobEvent 投递 |
| RegistrationSession | `plugins/Registration/RegistrationSession.*` | 抖动续租、退避重注册和可中断关停 |
| ExecutionStore | `plugins/Execution/ExecutionStore.*` | Start 幂等、执行状态、并发上限和终态保留 |

### 新执行链

```text
Client
  -> MasterHttpGateway：解析新 route_key 或转换旧 HTTP 路由
  -> WorkerRouter / JobManager：选择并固定 Worker，维护 Job 投影
  -> WorkerClient
  -> WorkerChannelPool
  -> TaskService：校验 expected_worker_instance_id，执行 StartTask / GetTask / CalculateTask
  -> TaskExecutor + TaskCoordinator：维护容量与固定任务绑定
  -> PluginManager：选择精确 Plugin 实例并统一调用 Runtime
  -> PluginRuntimeService：StartExecution / GetExecution / CalculateExecution
```

Standalone 使用相同的 `MasterHttpGateway`、`WorkerRouter` 与 `JobManager`，通过
`StandaloneWorkerExecution` 调用本地 `TaskExecutor`，其借用由 `StandaloneApp` 独立持有的 `PluginManager`。

### Worker 生命周期与后台预算

`WorkerApp` 是 Worker 进程唯一生命周期 owner，状态只允许
`Created → Starting → Running → Stopping → Stopped`，任一启动阶段失败进入 `Failed` 并按已完成阶段逆序回滚；
停止中的并发调用等待同一个停止 owner。RPC Server 和状态生产者停止后，Dispatcher 与 Reporter 先 join，最后才向
Master 注销，因而不会出现注销后的快照恢复注册。

TaskMonitor 每轮先按 Plugin 实例分组并轮转取样，同时受 `max_queries_per_cycle` 和 `max_concurrency` 约束；
HealthProbe 同样分批执行。停止信号发出后两者不再创建下一批 bthread，只等待当前固定窗口内具有 deadline 的 RPC。

### 配置边界

`common/Config/YamlReader` 只负责加载 YAML、路径遍历和基础类型转换。具体字段、默认值和字段间校验分别位于
`MasterApp.cpp::LoadMasterProcessConfig`、`WorkerApp.cpp::LoadWorkerProcessConfig`、
`StandaloneApp.cpp::LoadStandaloneProcessConfig` 及插件进程自己的配置 Adapter；各 `App` 同时负责组件装配和
生命周期，`Main` 只解析启动参数并调用对应加载入口。

### 状态来源

| 数据 | 单一事实源 |
|---|---|
| 插件当前可执行性 | Worker PluginDirectory 中未过期租约 |
| Master 调度拓扑 | WorkerDirectory 中未过期完整快照 |
| 异步插件执行状态 | Plugin ExecutionStore |
| Worker 任务状态 | Worker TaskCoordinator |
| 外部 Job 状态 | Master JobRegistry 投影 |
| 运行态诊断描述 | PluginRuntimeStore SQLite（非路由权威） |
| 持久身份 | `plugin_id` |
| 单次进程身份 | `instance_id` |

不要从 SQLite 或静态端点文件恢复路由。

> 开发流程、插件 ABI、HTTP 接口、配置字段和部署步骤等使用细节见 [reference.md](reference.md)。
