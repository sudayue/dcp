# DCP 完整架构设计方案

> **版本**：v3.1  
> **状态**：当前仓库对账前的目标架构基线  
> **适用范围**：DCP 仓库目录、模块边界、Plugin 身份、HTTP 兼容、Worker Task、Plugin Execution、进程托管、协议、数据库、构建和测试。  
> **上位关系**：本文件取代《DCP 完整结构设计方案 v2/v2.1》中与本文件冲突的内容；旧版必须在 `docs/refactor/historical-plans.md` 标记为 `SUPERSEDED` 或移入归档目录。历史专项方案是否仍有效，由实施计划的 P-1 对账阶段标记为 `ACTIVE / PARTIALLY_MERGED / SUPERSEDED / REVERTED`。

---

# 0. 本版新增的强制决策

## 0.1 必须先对账，再确定实际整改范围

目标架构不等于当前代码全部未实现。

当前仓库已经历多轮 Master、Worker、Plugin、Common 和配置重构。正式实施前必须核对：

```text
.planning/*
docs/*重构*.md
docs/*整改*.md
Git 历史提交
当前 src/
当前 test/
当前 CMake target
当前安装和部署脚本
```

每项目标必须标记为：

```text
DONE
PARTIAL
NOT_STARTED
REVERTED
SUPERSEDED
NOT_APPLICABLE
```

后续整改只处理当前分支中真实存在的差异，不重复实现已经完成的架构成果。

## 0.2 外部兼容策略冻结

### A. 旧 HTTP 请求 envelope：当前迭代保留兼容

当前迭代继续接受：

```json
{
  "id": 7,
  "input_payload": {
    "key": "value"
  }
}
```

该格式是**当前版本兼容接口**，不是永久 API 承诺。后续迭代可以在满足兼容下线门禁后移除。

当前约束：

1. 兼容逻辑只存在于 `master/Gateway/HttpGateway` 边界；
2. 进入 Master 核心前必须归一化为统一内部请求；
3. `JobManager`、`WorkerRouter`、Worker 和 Plugin 不感知旧 envelope；
4. 当前迭代必须保留回归测试；
5. 新请求格式与旧格式并存；
6. 兼容仅保证当前迭代的 HTTP 字段和请求语义，不保证旧的内部 Model route 或废弃 Plugin 身份；
7. 文档和运行日志应将旧格式标记为 deprecated，但当前迭代不得拒绝。

后续删除旧 envelope 必须同时满足：

```text
所有已知外部调用方完成迁移
旧格式调用可观测
连续约定窗口内旧格式调用量为 0
新格式回归测试和发布验证通过
发布说明提前公告
准备可回滚版本
由架构负责人和业务 Owner 明确批准
```

删除动作属于后续独立迭代，不纳入当前核心整改 Release R。

### B. 旧 Model `plugin_id` / route 行为：不兼容

新的 Model 身份合同生效后：

```text
plugin_id 必须符合当前 plugin.db 权威记录
route 必须为 model/<plugin_id>
```

不支持：

```text
旧 route 别名
旧 plugin_id 解释规则
双读旧新身份
静默回退旧 route
```

旧 HTTP envelope 中的 `id` 字段仍然保留，但解释为**当前有效 Model plugin_id**：

```text
id = 7
    ↓
PluginCatalog.ResolveModel(7)
    ↓
model/7
```

若 `7` 已不是当前有效 Model 身份，返回明确的 `NOT_FOUND` 或业务错误；不尝试旧身份推导。

当前版本上线前必须核对所有外部可调用的 `id`：

```text
收集外部实际使用的 Model id 清单
逐项映射到迁移后的 plugin.db
确认 id 仍指向预期 Model
发现冲突时调整迁移数据或协调调用方
形成带 Owner 的核对记录
```

旧 envelope 的 wire 兼容不等于 Model 身份兼容；若外部仍使用的 `id` 在迁移后失效，不得宣称该调用场景兼容。

### C. 旧 Host `plugin_id=-1`：不兼容

目标版本中：

```text
Host plugin_id 必须 > 0
route 必须为 host/<plugin_id>
```

所有以下行为直接拒绝：

```text
plugin_id = -1
Host 无 plugin.db 权威身份
以 model_info 为空推断 Host
任意自定义 Host route
```

不设置兼容 Adapter，不保留双轨注册。

部署前必须完成：

```text
Host 数据种子
Host 包配置
Host 启动参数
注册测试
部署清单
```

旧 Host 二进制或旧配置应快速失败并输出可操作错误。

## 0.3 managed Plugin 是独立架构演进

当前项目约束是：

```text
Worker 不拉起 Plugin；
Plugin 自启动后向 Worker 注册。
```

目标架构新增：

```text
managed local Plugin
    由 Worker 的 PluginSupervisor 托管

self-managed Plugin
    由 systemd、容器平台或外部系统管理
```

该变化记为：

```text
ADR-001：Worker 可托管 managed 本地 Plugin，同时保留 self-managed Plugin。
```

它是独立功能轨，不作为核心结构重构发布的强制前置条件。未启用 ADR-001 时，DCP 仍可按 self-managed 模式完整运行。

## 0.4 测试和 CMake 规则

测试目录保持：

```text
test/<module>/unit
test/<module>/integration
test/<module>/system
```

CMake：

```text
实体 target：lower_snake_case
内部 ALIAS：dcp::<name>
```

示例：

```cmake
add_library(dcp_worker_core ...)
add_library(dcp::worker_core ALIAS dcp_worker_core)
```

---

# 1. 架构目标

DCP 目标架构必须满足：

```text
模块职责可用一句话说明
代码入口可根据业务语义快速定位
目录不机械制造 namespace 层级
核心业务不依赖 protobuf 具体类型
运行状态和诊断持久化边界清楚
线程容量、排队和关闭行为可验证
Model 与 Host 共享实现只有一份
外部兼容只停留在系统边界
新增功能不要求修改无关模块
历史方案和当前方案有明确权威关系
```

明确禁止：

```text
God Object
Base/Common/Utils/Misc 垃圾桶
无限队列
隐式身份推断
旧新身份长期双轨
在日志中反向解析结构化状态
把目录层级机械映射成深 namespace
为未知需求创建空抽象层
```

---

# 2. 系统角色与术语

## 2.1 进程角色

```text
dcp_master
    北向接口、Job 管理、Worker 会话和路由

dcp_worker
    Task 执行、Plugin 管理、控制面上报

dcp_model_host
    加载一个 Model Plugin 并提供 Plugin Runtime RPC

dcp_plugin_host
    加载一个 Host Plugin 并提供 Plugin Runtime RPC

dcp_standalone
    进程内组合 Master/Worker 核心能力
```

## 2.2 三层执行术语

```text
Master  → Job
Worker  → Task
Plugin  → Execution
```

### Job

用户视角的业务任务，归 Master 管理。

### Task

Worker 接收到并协调的一次计算请求。

### Execution

Plugin Host 内部的一次实际插件调用。

不得在 Worker 层继续将 Task 核心类型命名为 Execution，也不得将 Plugin Host 的执行状态命名为 Task。

## 2.3 Plugin 类型

```text
Plugin
├── Model
└── Host
```

- `Model`：模型或算法 Plugin；
- `Host`：通用 Host Plugin；
- 两者都使用正数 `plugin_id`；
- 两者共用注册协议和 Runtime RPC；
- 两者的包格式、身份查询和 ABI 实现保持独立。

---

# 3. 仓库目标结构

```text
dcp/
├── CMakeLists.txt
├── conanfile.py
├── README.md
├── AGENTS.md
├── CLAUDE.md
├── CONTEXT.md
│
├── cmake/
│   ├── CompilerOptions.cmake
│   ├── Dependencies.cmake
│   ├── ProtoGeneration.cmake
│   ├── Sanitizers.cmake
│   └── Testing.cmake
│
├── conf/
│   ├── dcp.yaml
│   └── dcp.example.yaml
│
├── docs/
│   ├── architecture/
│   │   ├── overview.md
│   │   ├── source-layout.md
│   │   ├── plugin-system.md
│   │   ├── task-model.md
│   │   ├── compatibility.md
│   │   ├── dependency-rules.md
│   │   └── naming.md
│   ├── decisions/
│   │   ├── ADR-001-managed-plugin.md
│   │   └── README.md
│   ├── refactor/
│   │   ├── reconciliation.md
│   │   ├── historical-plans.md
│   │   ├── scope-baseline.md
│   │   ├── progress.md
│   │   └── risks.md
│   ├── deployment/
│   │   ├── distributed.md
│   │   ├── standalone.md
│   │   └── plugin-process.md
│   └── development/
│       ├── build.md
│       ├── testing.md
│       └── debugging.md
│
├── resources/
│   ├── db/
│   │   ├── plugin_schema.sql
│   │   ├── plugin_data.sql
│   │   └── migrations/
│   └── examples/
│       ├── model_info.json
│       └── plugin.yaml
│
├── scripts/
│   ├── dev/
│   ├── package/
│   └── compatibility/
│
├── src/
├── test/
└── packaging/
```

---

# 4. `src/` 目标结构

```text
src/
├── common/
│   ├── Config/
│   ├── Identity/
│   ├── Log/
│   └── Protocol/
│
├── plugins/
│   ├── Core/
│   │   ├── Execution/
│   │   ├── Registration/
│   │   └── Runtime/
│   ├── Model/
│   └── Host/
│
├── master/
│   ├── App/
│   ├── Gateway/
│   ├── Job/
│   ├── Worker/
│   ├── Protocol/
│   └── MasterMain.cpp
│
├── worker/
│   ├── App/
│   ├── Control/
│   ├── Task/
│   ├── Plugin/
│   └── WorkerMain.cpp
│
└── standalone/
    ├── App/
    ├── Adapter/
    └── StandaloneMain.cpp
```

Master 模块的多数目标组件可能已经在当前分支存在。最终实施范围由 P-1 对账确认，架构文档不假定所有目标均需重新开发。

---

# 5. `common/`

```text
src/common/
├── CMakeLists.txt
├── Config/
│   ├── YamlReader.h
│   └── YamlReader.cpp
├── Identity/
│   ├── Uuid.h
│   └── Uuid.cpp
├── Log/
│   ├── Log.h
│   ├── LogConfig.h
│   └── LogConfig.cpp
└── Protocol/
    ├── ProtocolValidation.h
    ├── ProtocolValidation.cpp
    ├── operation_status.proto
    ├── plugin_descriptor.proto
    ├── MasterWorker/
    │   ├── worker_control.proto
    │   └── worker_execution.proto
    └── WorkerPlugin/
        ├── PluginProtocol.h
        ├── plugin_registration.proto
        └── plugin_runtime.proto
```

准入条件：

1. 至少两个一级模块直接使用；
2. 不包含 Master、Worker、Model 或 Host 专属决策；
3. 不反向依赖业务模块；
4. API 足够稳定。

删除：

```text
common/Base/
```

禁止新增：

```text
Base/
Common/
Utils/
Misc/
Helper/
```

UUID 使用 Conan 管理的 `stduuid`，业务代码只依赖：

```cpp
namespace dcp::common {

std::string NewUuid();
bool IsUuid(std::string_view value);

}
```

第三方 UUID 类型不得渗透业务层。

---

# 6. Plugin 进程侧结构

## 6.1 `plugins/Core`

```text
src/plugins/Core/
├── Execution/
│   ├── ExecutionOptions.h
│   ├── ExecutionTypes.h
│   ├── ExecutionScheduler.h
│   ├── ExecutionScheduler.cpp
│   ├── ExecutionStore.h
│   ├── ExecutionStore.cpp
│   ├── ResultJson.h
│   └── ResultJson.cpp
├── Registration/
│   ├── RegistrationSession.h
│   └── RegistrationSession.cpp
└── Runtime/
    ├── PluginExecutor.h
    ├── RuntimeService.h
    ├── RuntimeService.cpp
    ├── SharedLibrary.h
    └── SharedLibrary.cpp
```

只允许 Model 和 Host 已经真实共享的实现进入 `Core`。

## 6.2 `plugins/Model`

```text
src/plugins/Model/
├── App/
│   ├── ModelHostApp.h
│   ├── ModelHostApp.cpp
│   ├── ModelHostConfig.h
│   └── ModelHostConfig.cpp
├── Package/
│   ├── ModelPackageInfo.h
│   ├── ModelPackageParser.h
│   ├── ModelPackageParser.cpp
│   ├── ModelLibrary.h
│   └── ModelLibrary.cpp
├── Registry/
│   ├── ModelIdentity.h
│   ├── ModelRegistry.h
│   └── ModelRegistry.cpp
├── Registration/
│   ├── ModelRegistration.h
│   └── ModelRegistration.cpp
├── Runtime/
│   ├── ModelLoader.h
│   ├── ModelLoader.cpp
│   ├── ModelRuntime.h
│   └── ModelRuntime.cpp
├── Sdk/
│   └── DcpModelApi.h
└── ModelHostMain.cpp
```

`ModelHost` 是进程名称，因此保留：

```text
ModelHostApp
ModelHostConfig
ModelHostMain.cpp
```

模块目录仍为 `Model/`。

## 6.3 `plugins/Host`

```text
src/plugins/Host/
├── App/
│   ├── PluginHostApp.h
│   ├── PluginHostApp.cpp
│   ├── PluginHostConfig.h
│   └── PluginHostConfig.cpp
├── Package/
│   ├── PluginManifest.h
│   ├── PluginManifestLoader.h
│   ├── PluginManifestLoader.cpp
│   ├── HostLibrary.h
│   └── HostLibrary.cpp
├── Registry/
│   ├── HostIdentity.h
│   ├── HostRegistry.h
│   └── HostRegistry.cpp
├── Registration/
│   ├── HostRegistration.h
│   └── HostRegistration.cpp
├── Runtime/
│   ├── HostRuntime.h
│   └── HostRuntime.cpp
├── Sdk/
│   └── IPlugin.h
└── PluginHostMain.cpp
```

当前 `IPlugin` 是内部 C++ ABI。是否升级为稳定 C ABI 属于后续决策，不阻塞本轮结构整改。

---

# 7. Execution 容量和状态语义

## 7.1 默认值唯一权威

```text
src/plugins/Core/Execution/ExecutionOptions.h
```

```cpp
inline constexpr std::size_t kDefaultMaxConcurrency = 4;
inline constexpr std::size_t kDefaultMaxQueueSize = 12;
```

YAML 可以覆盖，但其他源文件、测试和文档不得重复硬编码默认数字。

## 7.2 四类计数

```text
reserved
    已取得 AdmissionTicket，尚未 Commit

queued
    已 Commit，尚未开始

running
    正在执行

terminal
    Succeeded / Failed / Canceled，Store 中等待 TTL 清理
```

调度容量：

```text
in_flight = reserved + queued + running

running <= max_concurrency
queued <= max_queue_size
in_flight <= max_concurrency + max_queue_size
```

`terminal` 不占 Scheduler 容量。

因此：

```text
Store 中保留多少已完成记录
    不影响新请求是否可准入
```

## 7.3 AdmissionTicket

```cpp
class AdmissionTicket
{
public:
    AdmissionTicket(AdmissionTicket&&) noexcept;
    AdmissionTicket& operator=(AdmissionTicket&&) noexcept;
    ~AdmissionTicket();

    SubmitResult Commit(Task task);

private:
    // 未 Commit 析构时自动释放 reserved 容量。
};
```

规则：

```text
只能在请求调用栈内短暂持有
禁止保存为长期成员
未 Commit 自动释放
Commit 后 Scheduler 接管容量
Stopping 后不发新 Ticket
Shutdown 等待未决 Ticket 归零
```

## 7.4 调度规则

```text
同步和异步共享同一个 Scheduler
FIFO
有界队列
容量满立即拒绝
不支持同步插队
不支持优先级
不支持 algorithm 配额
不支持动态扩缩容
```

## 7.5 关闭策略

采用：

```text
停止接收
取消 queued
等待 running
关闭线程
销毁 Runtime
卸载动态库
```

排队异步 Execution：

```text
状态 → Canceled
原因 → HostStopping
```

排队同步请求：

```text
立即唤醒并返回 HOST_STOPPING
```

运行中的插件代码不得在线程边界强杀。若进程超出优雅关闭时间，仅由外部进程管理者或 `PluginSupervisor` 在进程边界发送 `SIGKILL`。

---

# 8. Runtime Service

目标：

```text
ModelRuntime ─┐
              ├── PluginExecutor ← RuntimeService
HostRuntime ──┘
```

最小接口：

```cpp
struct ExecResult
{
    bool success = false;
    std::string outputJson;
    std::string error;
};

class PluginExecutor
{
public:
    virtual ~PluginExecutor() = default;

    virtual ExecResult Execute(std::string_view inputJson) = 0;
    virtual bool IsHealthy() const = 0;
};
```

`RuntimeService` 负责：

```text
protobuf 边界适配
JSON/Struct 转换
同步执行
异步启动
异步查询
健康检查
错误码转换
Scheduler 和 Store 协调
```

不负责：

```text
动态库加载
plugin.db 查询
Plugin 注册
Model/Host 包解析
```

---

# 9. Worker 结构

## 9.1 目标目录

```text
src/worker/
├── App/
│   ├── WorkerApp.h
│   ├── WorkerApp.cpp
│   ├── WorkerConfig.h
│   └── WorkerConfig.cpp
├── Control/
│   ├── MasterControlClient.*
│   ├── RegistrationRecovery.*
│   ├── SnapshotState.*
│   ├── SnapshotReporter.*
│   └── JobEventDispatcher.*
├── Task/
│   ├── TaskService.*
│   ├── TaskExecutor.*
│   ├── TaskCoordinator.*
│   └── TaskCapacity.*
├── Plugin/
│   ├── PluginManager.*
│   ├── Registration/
│   ├── Directory/
│   ├── Client/
│   ├── Health/
│   ├── Store/
│   ├── Snapshot/
│   └── Process/
└── WorkerMain.cpp
```

最终删除或迁移：

```text
WorkerComponent
worker/Service/
worker/Runtime/   # 具体文件去向由 P-1 对账后确定
```

当前仓库不存在 `worker/Execution/` 时，不得创建“删除该目录”的虚假任务。

## 9.2 Task 模块

### `TaskService`

只负责 Worker RPC 边界：

```text
protobuf 转换
参数校验
调用 TaskExecutor
构造 response
```

### `TaskExecutor`

负责：

```text
同步 Task
异步 Start/Get
TaskCapacity
PluginManager 调用
TaskCoordinator
```

### `TaskCoordinator`

负责：

```text
job_id
task_id
plugin execution_id
状态映射
Job 事件
```

### `TaskCapacity`

负责 Worker 节点总 Task 容量，不替代单个 Plugin Host 的 `ExecutionScheduler`。

## 9.3 PluginManager

```cpp
dcp::worker::PluginManager
```

位置：

```text
src/worker/Plugin/PluginManager.*
```

管理：

```text
PluginRegistrationService
PluginRegistrationValidator
PluginDirectory
PluginChannelPool
PluginClient
PluginHealthMonitor
PluginRuntimeStore
PluginSnapshotBuilder
可选 PluginSupervisor
```

只负责：

```text
组件所有权
启动和停止
跨组件流程协调
对 TaskExecutor 提供统一入口
```

禁止直接实现：

```text
SQL
route map
brpc Channel 创建细节
健康线程循环
fork/exec
大段 Proto 字段校验
```

## 9.4 Plugin 子组件边界

### `PluginDirectory`

实时权威：

```text
instance_id → instance
route_key → replicas
plugin_id → route
capability → route
租约
健康状态
round-robin 游标
generation
```

### `PluginClient`

调用已选定实例：

```text
Handshake
CalculateExecution
StartExecution
GetExecution
HealthCheck
```

### `PluginChannelPool`

只管理 RPC Channel 缓存和失效。

### `PluginRuntimeStore`

`plugin_runtime.db` 诊断投影，不参与实时路由。

### `PluginHealthMonitor`

执行健康探测并请求 Directory 更新状态。

### `PluginSnapshotBuilder`

从 Directory 构建 Worker 快照。

---

# 10. Plugin 注册与身份

## 10.1 PluginDescriptor

```protobuf
enum PluginType {
    PLUGIN_TYPE_UNSPECIFIED = 0;
    PLUGIN_TYPE_MODEL = 1;
    PLUGIN_TYPE_HOST = 2;
}

message ModelDescriptor {
    string algorithm = 1;
}

message HostDescriptor {
    repeated string capabilities = 1;
}

message PluginDescriptor {
    int64 plugin_id = 1;
    PluginType type = 2;

    oneof detail {
        ModelDescriptor model = 10;
        HostDescriptor host = 11;
    }
}
```

当前 Model 仅允许一个有效 algorithm。未来多 algorithm 路由单独设计，不在本轮提前扩展。

## 10.2 注册静态校验

```text
plugin_id > 0
type 合法
route 与 type/plugin_id 一致
instance_id 格式合法
endpoint 语法合法
advertise endpoint 不能是 0.0.0.0
descriptor detail 与 type 一致
版本和摘要合法
```

不兼容：

```text
旧 Model route
旧 Model plugin_id 推导
Host plugin_id=-1
空 model_info 推断 Host
```

## 10.3 有界 Handshake

静态校验后，在 Directory 锁外执行：

```text
建立临时 Channel
调用 Handshake
校验 route、instance、version、metadata_digest
成功后提交 Directory
失败不落入 Directory
```

超时唯一权威：

```text
src/worker/Plugin/Registration/RegistrationOptions.h
```

`RegisterPlugin` 内不重试，重试由 Plugin 侧 `RegistrationSession` 负责。

---

# 11. Master 结构和 HTTP 兼容

## 11.1 目标目录

```text
src/master/
├── App/
├── Gateway/
│   ├── HttpGateway.*
│   └── WorkerControlGateway.*
├── Job/
│   ├── JobTypes.h
│   ├── JobManager.*
│   └── JobRegistry.*
├── Worker/
│   ├── PluginCatalog.h
│   ├── WorkerSession.h
│   ├── WorkerDirectory.*
│   ├── WorkerExecutionPort.h
│   ├── WorkerClient.*
│   ├── WorkerChannelPool.*
│   ├── WorkerRouter.*
│   └── WorkerSessionInvalidator.*
├── Protocol/
│   └── master_http.proto
└── MasterMain.cpp
```

根据当前审查，Master 的多数 Worker 组件可能已经完成。实施计划默认只保留对账后确认的收尾任务。

## 11.2 HttpGateway 的兼容职责

`HttpGateway` 接受：

### 旧格式

```json
{
  "id": 7,
  "input_payload": {
    "key": "value"
  }
}
```

### 新格式

可采用当前项目已经支持的标准请求格式。

两者统一转换成内部对象，例如：

```cpp
struct CreateJobCommand
{
    std::int64_t modelPluginId;
    JsonValue input;
};
```

然后：

```text
modelPluginId
    ↓
PluginCatalog.ResolveModel()
    ↓
当前 route：model/<plugin_id>
```

禁止：

```text
JobManager 解析旧 JSON
Worker 感知 HTTP envelope
Plugin 感知 id 字段
HttpGateway 尝试旧 route 或旧身份推导
```

## 11.3 PluginCatalog

提供 Master 只读能力：

```text
ResolveModel(plugin_id)
ListModels()
ListAlgorithms()
```

若当前 `WorkerDirectory` 已经直接提供这些稳定只读能力，则不强制为接口而接口；P-1 对账后决定是否保留独立 `PluginCatalog`。

---

# 12. Plugin 进程模式

## 12.1 self-managed

默认且始终支持：

```text
systemd / 容器 / 外部系统
    ↓
启动 dcp_model_host / dcp_plugin_host
    ↓
Plugin 主动注册 Worker
```

## 12.2 managed

启用 ADR-001 时：

```text
Worker PluginManager
    ↓
PluginSupervisor
    ↓
启动本地 Plugin Host
    ↓
Plugin 主动注册 Worker
```

目标目录：

```text
worker/Plugin/Process/
├── PluginSupervisor.*
├── PluginProcess.*
├── PluginSpec.h
└── PluginState.h
```

Supervisor 只负责：

```text
启动
停止
waitpid
异常重启
指数退避
PID 和进程状态
```

不负责：

```text
Plugin 注册
路由
RPC 调用
健康协议
SQLite
```

managed 功能可以在核心重构完成后独立发布。

---

# 13. 数据库

## 13.1 `plugin.db`

Plugin 身份权威。

`plugin_info` 合同：

```text
plugin_id   INTEGER PRIMARY KEY，必须 > 0
type        TEXT NOT NULL，仅允许 model / host
name        TEXT NOT NULL
version     TEXT NOT NULL
enabled     INTEGER NOT NULL，仅允许 0 / 1
created_at  TEXT NOT NULL
updated_at  TEXT NOT NULL
UNIQUE(type, name, version)
```

结构：

```text
plugin.db
├── plugin_info
├── model_info
└── host_info   # 仅在存在真实 Host 专属字段时增加
```

Model/Host 启动前必须查询权威身份。

## 13.2 `plugin_runtime.db`

Worker 实例诊断投影：

```text
instance_id
plugin_id
type
route_key
endpoint
state
last_seen_at
registered_at
```

特点：

```text
可重建
不是身份权威
不参与实时路由
```

---

# 14. 协议边界

```text
Client ↔ Master：
    master_http.proto

Master ↔ Worker：
    worker_control.proto
    worker_execution.proto

Worker ↔ Plugin：
    plugin_registration.proto
    plugin_runtime.proto

共享：
    operation_status.proto
    plugin_descriptor.proto
```

当前仓库仍可能存在 `scheduler.proto`。P-1 必须通过生成规则、include、service 使用点和 Git 历史将其定性为：

```text
ACTIVE      仍参与构建或运行
PARTIAL     部分职责已拆出但仍有剩余使用
ZOMBIE      不再使用，可删除
```

在完成代码证据核实前，不得直接删除，也不得继续按旧文档假定其职责。

---

# 15. Namespace 和命名

浅 namespace：

```cpp
dcp::common
dcp::plugin
dcp::master
dcp::worker
dcp::standalone
```

示例：

```cpp
dcp::worker::PluginManager
dcp::worker::TaskExecutor
dcp::plugin::ExecutionScheduler
dcp::master::HttpGateway
```

不使用：

```cpp
dcp::worker::plugin::registration::RegistrationService
```

必要业务前缀必须保留：

```text
PluginRegistrationService
PluginRuntimeStore
WorkerControlGateway
MasterControlClient
```

允许稳定缩写：

```text
HTTP RPC UUID JSON YAML DB ID TTL
```

上下文明确时可用：

```text
Exec Info Desc Ctx Cfg
```

避免：

```text
Reg Svc Mgr
PluginRegSvc
CommonUtil
RuntimeMgr
```

`PluginManager` 是例外，因为它确实拥有和管理 Plugin 子组件生命周期。

---

# 16. CMake target

实体：

```text
dcp_config
dcp_identity
dcp_log
dcp_protocol
dcp_protocol_validation
dcp_plugin_core
dcp_model_runtime
dcp_host_runtime
dcp_master_core
dcp_worker_core
dcp_standalone_core
```

ALIAS：

```text
dcp::config
dcp::identity
dcp::log
dcp::protocol
dcp::protocol_validation
dcp::plugin_core
dcp::model_runtime
dcp::host_runtime
dcp::master_core
dcp::worker_core
dcp::standalone_core
```

依赖方向：

```text
common ← plugins/Core ← Model
                      ← Host

common ← master
common ← worker

master core ← standalone
worker core ← standalone
```

禁止：

```text
common → business module
plugins/Core → Model/Host
worker → Model/Host 具体实现
master → Worker 具体实现
```

---

# 17. 测试结构

```text
test/
├── common/
│   └── unit/
├── plugins/
│   ├── unit/
│   └── integration/
├── master/
│   ├── unit/
│   ├── integration/
│   └── system/
├── worker/
│   ├── unit/
│   ├── integration/
│   └── system/
├── standalone/
│   ├── unit/
│   └── integration/
└── system/
```

当前迭代兼容测试合同：

```text
当前迭代旧 HTTP envelope 可用
旧 HTTP id 只解析为当前有效 Model plugin_id
旧 Model route 不兼容
Host plugin_id=-1 被拒绝
running/queued/reserved 容量正确
terminal 不占 Scheduler 容量
同步异步共享 Scheduler
关闭取消 queued、等待 running
WorkerComponent 不存在
PluginRuntimeService 只有一套公共实现
```

---

# 18. 历史文档权威关系

新增：

```text
docs/refactor/historical-plans.md
```

每份历史文档必须标记：

```text
ACTIVE
PARTIALLY_MERGED
SUPERSEDED
REVERTED
REFERENCE_ONLY
```

新版架构文档是统一上位目标，但不自动宣称历史目标全部未完成。

代码和 Git 历史始终优先于旧文档中的“已完成”标记。


当前文档集必须立即建立权威索引：

```text
v3.1 / v2.1        ACTIVE
v3.0 / v2.0        SUPERSEDED
v2.1 / v1.1        REFERENCE_ONLY
更早版本            ARCHIVED
```

旧文档文件头或归档索引必须显式指向当前 ACTIVE 版本，避免读者从旧文档直接开工。

---

# 19. 最终主链路

```text
旧/新 HTTP 请求
    ↓
HttpGateway 归一化
    ↓
JobManager
    ↓
WorkerRouter
    ↓
Worker TaskService
    ↓
TaskExecutor
    ↓
PluginManager
    ↓
PluginDirectory + PluginClient
    ↓
RuntimeService
    ↓
ExecutionScheduler
    ↓
ModelRuntime / HostRuntime
```

managed 进程模式：

```text
PluginManager
    ↓
PluginSupervisor
    ↓
dcp_model_host / dcp_plugin_host
    ↓
主动注册 Worker
```

self-managed 模式保持不变。

---

# 20. 架构完成标准

```text
历史计划已对账
真实剩余范围已剪裁
当前迭代旧 HTTP envelope 有兼容测试
旧 Model route 无兼容分支
Host -1 注册路径不存在
WorkerComponent 删除
PluginManager 边界清楚
Task/Execution 术语清楚
Scheduler 容量语义精确
RuntimeService 统一
数据库身份和运行投影边界清楚
managed 功能不阻塞核心重构发布
```
