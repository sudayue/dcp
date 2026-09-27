# DCP 系统架构

## 1. 总体结构

DCP 只有两条正式运行链路：

```text
分布式：Client -> Master -> Worker -> Plugin Process
单机：  Client -> Standalone(MasterApp + WorkerApp) -> Plugin Process
```

Standalone 不维护本地任务旁路，而是在同一进程内组合正式 `MasterApp` 与 `WorkerApp`；两者仍通过 localhost brpc 调用，因此同步、异步、状态映射和故障语义与分布式模式一致。

| 进程 | 主要职责 |
|---|---|
| Master | 北向 HTTP、Job 投影、Worker 选择、南向控制面和运行态投影 |
| Worker | Plugin 注册/心跳、异步转发计算和完整 Plugin 集合上报 |
| ModelHost | 加载 ZIP 模型包，通过纯 C ABI 执行算法 |
| PluginHost | 加载同工具链构建的 `IPlugin` 动态库 |
| Standalone | 组合正式 Master 与 Worker，不复制业务实现 |

Worker 不扫描、解压或拉起 Plugin Process。插件由部署脚本、systemd 或外部编排系统启动，并主动向 Worker 注册。

## 2. Master

`MasterApp` 是唯一生命周期组合根：

```text
MasterApp
├── HttpServer           cpp-httplib 北向 HTTP Server
├── HttpGateway          HTTP 路由、JSON 与业务适配
├── JobService           同步/异步共用的单次执行编排
├── JobExecutor          真实有界队列、异步并发窗口
├── JobRegistry          同步拥有 JobTable（状态、终态保留与结果预算）
├── WorkerService        同步拥有 WorkerDirectory（实例、心跳、容量与路由）
├── WorkerClient         Master -> Worker v2 Calculate RPC
├── MasterControlV2Rpc   Worker -> Master 注册、心跳与 Plugin 报告
├── RuntimeDb            单向运维投影
└── Worker 控制 brpc::Server
```

### 2.1 同步调用

1. `HttpGateway` 解析 `route_key` 和 JSON。
2. `JobService::CalculateAsync` 经 `WorkerService::ReserveWorker` 原子预留容量并固定 `WorkerDispatchTarget`。
3. `WorkerClient::CalculateAsync` 发起异步 brpc 调用；请求状态持有 Controller、response 和 Channel。
4. 回调交付统一 `ExecutionOutcome`，仅 HTTP handler 通过 future 等待结果；RPC handler 不等待下游。

### 2.2 异步调用

1. `JobService::StartJob` 创建 `JobRecord`（PENDING）并提交到有界执行器，队列满即拒绝。
2. 单个 ExecutionQueue 合并唤醒派发泵，在 `maxInflight` 窗口内经 `WorkerService::ReserveWorker` 固定 Worker 实例并发起 `CalculateAsync`，不创建等待线程。
3. `JobRegistry` 在原 bthread 锁内委托 `JobTable` 执行状态迁移、预算回收及清理；终态不可重复完成。
4. Worker 调用传输失败或实例失效时，本次 Job 失败，不跨 Worker 重放。

计算完成函数允许立即执行，也可能稍后执行；完成权只交付一次。WorkerReservation、Worker Permit 和 Job 并发窗口随请求状态持有，覆盖完成回调与捕获对象清理。禁止在自身完成函数中调用排空式 Stop。

Master 的 `Close()` 先关闭新计算与 HTTP 接纳、取消排队 Job，保留 Worker 控制面；`Stop()` 等待在途回调后才释放依赖。排空超过 30 秒仅告警，继续等待。Standalone 依次执行 Master.Close、Worker.Stop、Master.Stop。

## 3. Worker

`WorkerApp` 负责组件装配、启动回滚和停止顺序：

```text
WorkerApp
├── PluginDirectory            同步拥有 PluginCatalog（实例、心跳 TTL 与路由）
├── PluginClient               固定实例 v2 Calculate/Probe 客户端
├── PluginService              注册、心跳、超时清理和逻辑投影
├── PluginRegistrationV2Rpc    Plugin -> Worker 注册/心跳适配
├── TaskService                同步拥有 TaskAdmission，并管理 permit 与停止等待
├── WorkerExecutionV2Rpc       Master -> Worker Probe/Calculate 适配
├── MasterSession              Worker 注册、心跳、完整 Plugin 报告与恢复
└── brpc::Server
```

`PluginDirectory` 是 Worker 内实时 Plugin 状态的唯一事实源。`TaskService` 在接纳任务时固定 Plugin 实例；旧 `instance_id` 的心跳或延迟失败只能驱逐对应旧实例，不能误伤同 endpoint 的新实例。

`MasterSession` 维护 Worker 注册、5 秒心跳和 dirty-coalescing 的完整 `ReportPlugins` 上报；Master 重启或返回 `registered=false` 时重新注册并重放当前 Plugin 集合。

停机时停止上报线程和 RPC 入口，不存在额外的 Worker Unregister 业务协议。

## 4. Plugin Process

ModelHost 与 PluginHost 共享以下框架能力：

```text
配置 YAML
  -> PluginIdentityResolver 读取 plugin.db Schema v5
  -> ModelExecutor / HostExecutor 加载包
  -> PluginRuntime 提供 Probe/Calculate
  -> RegistrationSession 主动注册、心跳并在 Worker 重启后重新注册
```

- `PluginKey(type, subtype, id)`：`plugin.db` 中的稳定逻辑身份，复合身份已启用（id 仅在 `(type, subtype, id)` 整体内唯一）。
- `route_key`：执行路由，格式为 `type/<id>` 或 `type/<subtype>/<id>`。
- `instance_id`：一次进程启动生成的不可复用实例标识，只用于 Plugin/Worker runtime fencing，不进入 PluginKey、HTTP 或 RuntimeDb。
- `plugin.db`：Schema v5 静态身份库。
- `plugin_runtime.db`：Master/Standalone 写入的单向运维投影。

部署侧职责分离：运维身份是 type + 实例名（`conf/plugins/{models,hosts}/<name>.yaml`、PID 文件、systemd 实例），路由身份是完整 PluginKey；逻辑插件包路径 `plugins/{type}/[<subtype>/]<id>/` 由 PluginKey 派生。

`PluginRuntime::Impl` 直接拥有 pending/running 请求集合与 Running/Faulted/Stopping/Stopped 状态。
集合大小就是容量事实；输入/结果校验在 Runtime 内完成，不再保留独立影子计数。
算法在实际执行线程运行，单个共享看门狗监视最早期限，等待项不创建线程。
首次执行看门狗超时进入 Faulted，唤醒全部排队请求并永久拒绝新计算；实际运行槽仅在算法真正结束后归还。
执行线程持有 Runtime 实现、执行器及动态库，RPC 返回不代表算法结束。禁用看门狗（运行时 executionTimeout 为 0）仍使用受管理的执行线程。

两类 Host 停止顺序为：关闭 RPC 接纳、请求 Runtime 停止、停止注册会话、等待 RPC handler 收敛、等待实际执行、释放资源。
首次故障或停止启动 `plugin.shutdown_timeout_ms` 截止时间（默认 5000ms，必须为正），重复 Stop 不延长。
Runtime 库等待有界且不终止调用进程；两类可执行程序独立监视同一截止时间，超期失败退出（退出码 2），不依赖 Join 或析构返回。
故障即使在期限内清理完成也返回非零；普通停止清理成功返回 0。

## 5. Standalone

`StandaloneApp` 只组合正式组件：

```text
StandaloneApp
├── MasterApp(readyOnStart=false)
└── WorkerApp(master=127.0.0.1:<control>, endpoint=127.0.0.1:<worker>)
```

启动顺序是 Master 控制面先监听、Worker 完成正式注册、最后发布 ready；失败时逆序回滚。HTTP、Master 控制端口和 Worker RPC 端口必须互不冲突。

## 6. 数据与状态边界

| 数据 | 权威来源 | 用途 |
|---|---|---|
| Plugin 静态身份 | `plugin.db` Schema v5 | `(type, subtype, id)/name/package_version/enabled` |
| Worker/Plugin 实时路由 | Worker 内存 | 调度和执行 |
| Master Job 状态 | `JobRegistry` | 北向查询与事件收敛 |
| 运维状态 | `plugin_runtime.db` | `dcpctl status` 只读投影 |
| PID | manual PID 文件或 systemd MainPID | 精确进程控制 |

`dcpctl` 只有在进程身份、owner PID、ready 和对应 Worker/Plugin 投影一致时才显示 `RUNNING`；否则显示 `STOPPED` 或 `UNKNOWN`。

## 7. 职责与依赖方向

| 层次 | 业务职责 | 依赖规则 |
|---|---|---|
| core | 状态转换、路由、容量、TTL、结果预算和校验 | 不依赖 brpc/bthread/butil、Proto、runtime、rpc 或 app；不拥有同步与后台任务 |
| runtime | 业务表的同步所有者、执行器、清理与在途生命周期 | 依赖 core，bthread 等实现依赖为 PRIVATE |
| rpc | 客户端、服务桩、Proto/HTTP 转换、通信会话 | 调用 runtime，依赖对应协议目标 |
| app | 配置、组件创建、启动回滚与停机 | 装配正式 runtime 和 rpc |

以下箭头表示构建目标依赖，三个模块各自遵循同一方向：

```mermaid
flowchart TD
    executable[进程入口] --> app[对应模块 app]
    app --> rpc[对应模块 rpc]
    app --> runtime[对应模块 runtime]
    rpc --> runtime
    runtime --> core[对应模块 core]
    rpc --> protocol[v2 协议 / HTTP]
    core --> contract[执行与身份合同 / 字段校验]
    standalone[dcp_standalone_core] --> master[dcp_master_app]
    standalone --> worker[dcp_worker_app]
```

Master 与 Worker 的 core/runtime/rpc/app 均禁止互链；Plugin 各层禁止反向依赖两者。Worker 全部生产目标禁止 SQLite。Standalone 与跨模块集成测试可以组合正式目标。

业务类型继续放在现有 `Job`、`Worker`、`Plugin`、`Task`、插件 `Core` 目录；不另建 Domain 目录。每个实现文件只属于一个生产目标，依赖门禁检查实际编译和链接证据。

### 7.1 状态所有者与锁范围

| 业务状态 | 外围所有者 | 同步与外围工作 |
|---|---|---|
| `JobTable` | `JobRegistry` | 原 bthread 锁内迁移、查询和预算操作；时间由外围采样 |
| `WorkerDirectory` | `WorkerDirectoryOwner`，由 `WorkerService` 与在途预留共享持有 | 选择和占用在同一原 bthread 临界区；释放也经该锁；SQLite 投影在锁外 |
| `PluginCatalog` | `PluginDirectory` | 原 bthread 锁内登记、选择、心跳及移除；注册日志、通知回调在锁外 |
| `TaskAdmission` | `TaskService::Impl` | 原 std::mutex 内准入/释放，condition_variable 等待排空；完整计算不持锁 |
| pending/running 请求集合 | `PluginRuntime::Impl` | std::mutex 内准入与状态转换；算法、回调与结果校验在锁外 |

目录查询返回值或快照，不暴露内部容器引用。核心时间操作显式接收 steady_clock 时间点；查询过滤过期实例，定时清理才实际移除，不新增每次查询前的全表清扫。

`WorkerReservation` 属于 runtime，move-only 且精确释放一次。它共享持有同步所有者和不透明旧槽位；服务销毁或 endpoint 替换后，旧预留仍可安全归还旧实例容量。核心不使用原子计数。

`WorkerRegistration`、`PluginRegistration` 负责票号与并发提交。固定锁顺序为注册协调锁→目录锁；Probe 在锁外，回到锁内验证最新票号后提交。慢 Probe 不覆盖更新注册。

`PluginService` 通过执行函数调用客户端。通道复用与条件淘汰属于 RPC Client；App 接线显式移除及停止清理，保留原触发点，缓存淘汰不销毁在途调用持有的通道。

### 7.2 生命周期

- Master：先撤销 ready，停止 HTTP 与控制面 Server 接纳并等待 handler，再停止 JobService 和目录清理，最后释放组件及数据库。
- Worker：关闭 Task RPC 准入，停止/等待 RPC handler，排空 TaskService，停止 MasterSession 并切断回调目标，停止 Plugin 清理并清空目录/通道，最后释放任务组件。启动失败按已完成阶段回滚。
- Plugin：保持第 4 节的截止时间和退出策略；RPC 超时不提前归还真实槽位，执行线程持有执行器及动态库直到实际退出。
- Standalone：组合正式 App，保持 Master→Worker 启动和逆序回滚，业务通信仍经过 localhost RPC。

## 8. 构建目标

| 模块 | 业务核心 | 运行时 | 通信 | 装配 / 入口 |
|---|---|---|---|---|
| Master | `dcp_master_core` | `dcp_master_runtime` | `dcp_master_rpc` | `dcp_master_app` / `dcp_master` |
| Worker | `dcp_worker_core` | `dcp_worker_runtime` | `dcp_worker_rpc` | `dcp_worker_app` / `dcp_worker` |
| Plugin | execution contract 与 Plugin 类型 | `dcp_plugin_runtime` | `dcp_plugin_rpc` | `dcp_plugin_app` / `dcp_model_host`、`dcp_plugin_host` |
| Standalone | 复用正式核心 | 复用正式运行时 | 复用正式通信 | `dcp_standalone_core` / `dcp_standalone` |

基础能力仍使用 `dcp_protocol_*_v2`、`dcp::execution_contract`、`dcp::config`、`dcp::log` 等窄目标。

具体配置、HTTP、测试和部署命令见 [reference.md](reference.md)。

### 执行实例隔离合同

Master 固定 `WorkerDispatchTarget` 后，WorkerCalculateRequest 必须携带该目标的 `expected_instance_id`（字段 3）；
Worker 固定 PluginTarget 后，PluginCalculateRequest 必须携带该目标的 `expected_instance_id`（字段 2）。
两级适配器在业务门禁前拒绝空身份或失配身份，并返回响应字段 4 `error_code=INSTANCE_MISMATCH`，不调用算法。
客户端不重新查询目录替换目标，不自动改投或重放；缓存以 endpoint 和实例身份区分，调用失败只清理本次条目。
Plugin 失配仅按原 PluginTarget 清理目录；Worker 失配仅按原 WorkerDispatchTarget 清理 Worker 会话。

### RuntimeDb 本机所有权

RuntimeDb 的路径先绝对化并解析已有符号链接，再通过稳定的 `<规范路径>.lock` 文件取得本机非阻塞 flock 排他锁。
取得锁后才允许删除数据库、WAL、SHM 或写入元数据；owner 冲突令 Master/Standalone 启动失败。
普通投影故障保持业务降级语义，已取得的锁一直持有到 Close：先关闭 SQLite，再关闭锁描述符，不删除锁文件。
锁描述符 close-on-exec，进程异常退出后由内核释放；锁只约束本机 owner，不承担分布式协调。
