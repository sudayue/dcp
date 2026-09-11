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
| Worker | Plugin 注册/心跳、同步任务执行和完整 Plugin 集合上报 |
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
├── JobExecutor          固定线程数、有界异步队列
├── JobRegistry          Job 状态投影与终态保护
├── WorkerService        Worker 实例、心跳、Plugin 集合、容量预留与路由
├── WorkerClient         Master -> Worker v2 Calculate RPC
├── MasterControlV2Rpc   Worker -> Master 注册、心跳与 Plugin 报告
├── RuntimeDb            单向运维投影
└── Worker 控制 brpc::Server
```

### 2.1 同步调用

1. `HttpGateway` 解析 `route_key` 和 JSON。
2. `JobService::Calculate` 经 `WorkerService::ReserveWorker` 原子预留容量并固定 `WorkerDispatchTarget`。
3. `WorkerClient` 调用该 Worker 的 `Calculate` RPC。
4. 调用结果转换为统一 `WorkerCallStatus` 后返回 HTTP。

### 2.2 异步调用

1. `JobService::StartJob` 创建 `JobRecord`（PENDING）并提交到有界执行器，队列满即拒绝。
2. 执行线程经 `WorkerService::ReserveWorker` 固定 Worker 实例后发起 `Calculate`。
3. `JobRegistry` 只接受合法状态迁移（PENDING → RUNNING → SUCCESS/FAILED）。
4. Worker 调用传输失败或实例失效时，本次 Job 失败，不跨 Worker 重放。

## 3. Worker

`WorkerApp` 负责组件装配、启动回滚和停止顺序：

```text
WorkerApp
├── PluginDirectory            实时 Plugin 实例、心跳 TTL 与路由
├── PluginClient               固定实例 v2 Calculate/Probe 客户端
├── PluginService              注册、心跳、超时清理和逻辑投影
├── PluginRegistrationV2Rpc    Plugin -> Worker 注册/心跳适配
├── TaskService                同步执行与本地容量门禁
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

`PluginRuntime` 负责同步 Calculate 的本地并发门禁，状态为 Running/Faulted/Stopping/Stopped。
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

## 7. 依赖方向

```text
common <- plugins core
common <- worker
common <- master
worker <- standalone
master <- standalone
plugins host executables -> plugins core
```

硬约束：

- Master 不链接 `dcp_worker_core`，正式调用只通过 RPC。
- Worker 不链接 `dcp_master_core`。
- Standalone 可以同时链接 Master 与 Worker，但不得实现第三套任务语义。
- 核心业务类型不依赖 protobuf；Proto 转换停留在 RPC/HTTP 适配层。
- Plugin Process 不反向依赖 Master 或 Worker 实现。

## 8. 构建目标

| 目录 | 主要目标 |
|---|---|
| `src/common` | `dcp_protocol_*_v2`、`dcp::config`、`dcp::log` 等基础目标 |
| `src/master` | `dcp_master_core`、`dcp_master` |
| `src/worker` | `dcp_worker_core`、`dcp_worker` |
| `src/standalone` | `dcp_standalone_core`、`dcp_standalone` |
| `src/plugins` | `dcp_plugin_runtime`、`dcp_model_host`、`dcp_plugin_host` |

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
