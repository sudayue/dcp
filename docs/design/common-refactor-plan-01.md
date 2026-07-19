# DCP Common、插件路由与任务模型可执行重构计划

## 1. 文档目的

本文档描述 DCP Common、插件路由、租约、任务协议和 HTTP 接口的可执行重构方案。

方案以当前仓库为基线，要求每个阶段结束时均可编译、可测试，不允许长期保留半迁移状态。

目标调用链：

```text
外部 HTTP 请求
    -> route_key
    -> Master 选择 Worker
    -> Worker 选择 Plugin 实例
    -> Plugin 执行
```

异步任务职责：

```text
Master：拥有外部 Job 生命周期和查询结果
Worker：维护 Job 到 Plugin 实例的绑定
Plugin：拥有真实 Execution 状态和执行结果
```

---

## 2. 已确认的设计决策

### 2.1 路由与身份

- 外部调用方只指定 `route_key`。
- Master 根据 `route_key` 选择 Worker。
- Worker 根据 `route_key` 选择 Plugin 实例。
- `plugin_id` 表示稳定插件或模型包身份。
- `instance_id` 表示一次 Plugin 进程生命周期。
- 同一 `plugin_id` 可以同时存在多个 `instance_id`。
- 一个 Plugin 实例只注册一个 `route_key`。

### 2.2 租约

- Plugin 主动续租。
- Worker 使用单调时钟维护 `lease_expires_at`。
- Worker 每秒扫描并原子清理过期实例。
- Worker 选择实例时必须再次检查租约是否有效，不能依赖清理线程已经运行。
- Worker 保留反向 `HealthCheck`，用于检查 Plugin Runtime endpoint。
- `HealthCheck` 成功不能刷新租约，续租与反向可达性是两条独立信号。
- 删除 `generation`。
- 删除 `lease_token`。
- 续租和注销通过 `plugin_id + instance_id` 条件执行。

`instance_id` 必须满足：

- Plugin 启动时生成 UUID v4。
- 同一进程重试注册时保持不变。
- Plugin 进程重启后生成新值。
- 不允许复用历史 `instance_id`。

### 2.3 异步任务

- `job_id` 同时作为外部 Job ID 和本次 Execution ID。
- 当前不支持同一 Job 的跨 Worker 或跨 Plugin 实例自动重试。
- 实例失败后，Job 进入失败状态。
- 不引入 `attempt_id`。
- 不引入 `deadline_ms`。
- 重复 `StartExecution(job_id)` 必须幂等，不能重复启动计算。

未来增加跨实例重试时，再引入独立 `attempt_id`，不得改变现有 `job_id` 语义。

### 2.4 数据格式

- 输入仅支持 JSON object。
- 内部请求使用 `string payload_json` 透传 JSON 原文。
- Plugin 负责解析业务输入。
- Plugin 返回前将结果校验并转换成 `google.protobuf.Struct`。
- Worker 和 Master 不解释插件 payload/result 的业务字段。
- 不使用 `bytes` 承载当前 JSON HTTP 数据，避免 protobuf JSON 映射产生 Base64。

### 2.5 兼容性

- DCP 内部 Proto 不提供滚动升级兼容。
- Master、Worker、Plugin 必须协调停止、统一替换、统一启动。
- 不允许新旧内部协议进程混合运行。
- HTTP 保留当前旧路由，新增路由与旧路由进入同一内部处理流程。
- 删除旧 HTTP 路由必须单独立项，并满足明确的弃用条件。

---

## 3. 本次范围

本次完成：

- Common 配置职责整理。
- 公共操作状态协议。
- `route_key` 校验和两级路由。
- 多 Plugin 实例注册表。
- Plugin 主动续租。
- 注册前反向 Handshake。
- Worker 能力快照扩展。
- Master Job、Worker 绑定、Plugin Execution 三层职责落地。
- 新旧 HTTP 路由并存。

本次不完成：

- 同一 Job 的跨实例自动重试。
- Job/Execution 持久化和进程重启恢复。
- 任务取消。
- 算法检查点和断点续算。
- 多 route Plugin 实例。
- 异构 payload 编码。
- 旧 HTTP 路由删除。
- 全项目无关命名或格式化。

---

## 4. 模块职责

### 4.1 Master

Master 负责：

- 接收和校验 HTTP 请求。
- 维护 Worker 在线状态、实例身份和快照 revision。
- 维护 `route_key -> Worker` 路由目录。
- 创建并维护全局 `JobRecord`。
- 选择 Worker 并创建任务。
- 接收 Worker 上报的任务状态事件。
- 保存最终 Job 状态和结果。
- 响应外部 Job 查询。

Master 不理解：

- `plugin_id` 的内部结构。
- Plugin `instance_id`。
- Plugin RPC endpoint。
- Plugin 租约到期时间。

旧 HTTP 兼容 Adapter 可以暂时读取插件别名映射；该映射不得进入新的 Job 核心接口。

### 4.2 Worker

Worker 负责：

- 接收 Plugin 注册、续租和注销。
- 注册成功前反向执行 Handshake。
- 周期回收过期租约。
- 周期反向探测 Plugin Runtime 健康状态。
- 维护 Plugin 实例和 route 索引。
- 聚合 `supported_route_keys`。
- 根据 `route_key` 选择一个 READY 实例。
- 建立 `job_id -> instance_id` 绑定。
- 调用 Plugin `StartExecution`。
- 轮询 Plugin `GetExecution`。
- 向 Master 上报 Job 状态事件。
- 在 Plugin 租约过期或实例失效时终止相关 Job 监控并报告失败。

Worker 不负责：

- 生成外部 `job_id`。
- 决定跨实例重试。
- 长期保存最终 Job 查询结果。

### 4.3 Plugin

Plugin 负责：

- 生成并保存本进程 `instance_id`。
- 声明 `route_key`、`plugin_id`、版本和 endpoint。
- 主动注册和续租。
- 响应 Worker Handshake。
- 幂等创建 Execution。
- 保存真实 Execution 状态、进度和结果。
- 响应 Worker 的 Execution 查询。
- 按 TTL 清理终态 Execution。

### 4.4 Common

Common 只提供稳定、跨模块复用的基础能力：

- UUID。
- YAML 基础读取。
- 日志。
- 公共 Proto。
- 公共协议校验函数。

Common 不包含：

- Master 调度策略。
- Worker PluginRegistry。
- App 业务配置字段。
- Plugin 业务解析。
- Job 或 Execution 存储实现。

---

## 5. Common 目标结构

```text
src/common/
├── Base/
│   └── Uuid.h
├── Config/
│   ├── YamlReader.h
│   └── YamlReader.cpp
├── Log/
│   ├── Log.h
│   ├── LogConfig.h
│   └── LogConfig.cpp
└── Protocol/
    ├── ProtocolValidation.h
    ├── ProtocolValidation.cpp
    ├── operation_status.proto
    ├── MasterWorker/
    │   ├── worker_control.proto
    │   └── worker_execution.proto
    └── WorkerPlugin/
        ├── plugin_registration.proto
        └── plugin_runtime.proto
```

不创建：

```text
Common/Routing/
RouteKey 类
plugin_descriptor.proto
全局 AppConfig
```

所有新增头文件使用传统 include guard，不使用 `#pragma once`。

---

## 6. UUID

保留 header-only UUID v4 生成能力，并增加校验函数：

```cpp
namespace dcp {

std::string GenerateUuidV4();
bool IsValidUuid(std::string_view value);

}  // namespace dcp
```

用途：

```text
instance_id：原始 UUID
request_id：可使用 req- 前缀
job_id：可使用 job- 前缀
```

`instance_id` 的 UUID 校验在 Plugin 注册输入边界执行。

---

## 7. 配置迁移

### 7.1 YamlReader

Common 只提供 YAML 基础 Adapter：

```cpp
class YamlReader
{
public:
    explicit YamlReader(const std::filesystem::path& path);

    bool Has(std::string_view path) const;

    template <typename TValue>
    TValue Get(std::string_view path) const;

    template <typename TValue>
    TValue GetOr(std::string_view path, TValue defaultValue) const;
};
```

`Get` 和 `GetOr` 的模板定义放在头文件中，避免调用方新增基础类型时产生链接错误。

YamlReader 负责：

- 加载文件。
- 遍历嵌套节点。
- 基础类型转换。
- 将 yaml-cpp 异常转换为统一中文错误。

YamlReader 不负责业务默认值和字段间校验。

### 7.2 App 配置归属

配置类型归属对应模块，但 App 不直接打开 YAML 文件。

保持以下依赖方向：

```text
模块 Config/YAML Adapter
    -> 类型化 AppOptions
    -> App
```

例如：

```cpp
struct MasterAppOptions
{
    int port;
    int workerControlPort;
    MasterInitConfig masterConfig;
};
```

`MasterConfig.cpp` 使用 YamlReader 构建 `MasterAppOptions`，`MasterMain.cpp` 只选择配置文件并调用该 Adapter，
测试直接构造 `MasterAppOptions`。这样具体字段、默认值和字段间校验均归属 Master 模块，而 `MasterApp.cpp`
只负责组件装配与生命周期。

Worker、Standalone 和 Plugin 使用相同方式，各自以模块内的 `*Config.cpp` 承担 YAML 字段映射。

最终删除 Common 中的 `AppConfig`、`MasterConfig`、`WorkerConfig` 和 `StandaloneConfig`。

---

## 8. route_key

### 8.1 语义

`route_key` 是外部可见的逻辑能力字符串：

```text
model/0
model/1
route_planner
```

不创建 RouteKey 类，Proto 和模块接口直接使用 `std::string`。

### 8.2 校验规则

规则固定为：

- 总长度为 1～128 字节。
- 单段长度为 1～64 字节。
- 允许字符为 `a-z`、`0-9`、`_`、`-`。
- `/` 只作为段分隔符。
- 不允许空段。
- 不允许 `.` 和 `..`。
- 不允许首尾 `/`。
- 不执行隐式大小写转换。

Master HTTP Gateway 和 Worker Plugin 注册必须调用同一个共享函数：

```cpp
bool IsValidRouteKey(std::string_view routeKey);
```

不得在 Master 和 Worker 复制两套校验实现。

bRPC 会规范化 URL 斜杠。若 HTTP 需要拒绝重复斜杠，Gateway 必须同时检查原始 URI，不能只检查 `unresolved_path()`。

---

## 9. 插件身份和租约

### 9.1 plugin_id

本次不改变当前 `plugin_id` 的稳定身份语义。

ModelManager 继续使用规范化 `model_info.json` 的内容摘要作为稳定 `plugin_id`。

PluginHost 继续使用 manifest 中声明的稳定 `plugin_id`。

不在本次重构中：

- 改为展示名称。
- 删除类型前缀。
- 增加实例序号。
- 从 `plugin_id` 反向解析业务字段。

展示名称使用独立 `display_name`，不得作为注册表主键。

### 9.2 instance_id

`instance_id` 是运行实例主键：

```text
instance_id = UUID v4
```

Worker 通过 `instance_id` 区分同一 Plugin 的多个运行进程。

### 9.3 租约

注册成功后 Worker 返回租约 TTL，默认值为 30 秒。

Plugin 默认在 `TTL / 3` 时续租，并加入 ±10% jitter。

Worker 使用 `std::chrono::steady_clock` 计算租约到期时间。

Worker 默认每 1 秒执行一次过期扫描。即使过期扫描尚未删除记录，实例选择也必须排除
`lease_expires_at <= now` 的实例。

续租成功条件：

```text
instance_id 存在
&& 当前记录的 plugin_id 与请求一致
&& 当前租约尚未过期
```

过期后的续租返回 `NOT_FOUND`，Plugin 必须重新注册。

注销只删除完全匹配的 `plugin_id + instance_id`。

### 9.4 反向健康探测

Plugin 主动续租不能证明其对外 Runtime endpoint 可用，因此 Worker 保留反向 `HealthCheck`：

- 默认探测周期为 30 秒。
- 单次 RPC 超时为 1 秒。
- 连续两次失败后驱逐实例。
- 任意一次成功的 Handshake、HealthCheck、StartExecution 或 GetExecution 将连续失败计数清零。
- 租约过期立即驱逐，不等待健康探测失败阈值。
- HealthCheck 成功不得延长 `lease_expires_at`。

第一次健康探测失败只记录失败次数，不立即从 READY 候选池删除，避免瞬时网络抖动造成错误驱逐。

---

## 10. OperationStatus

文件：

```text
src/common/Protocol/operation_status.proto
```

定义：

```proto
syntax = "proto3";

package dcp.v1;

enum OperationCode {
    OPERATION_CODE_UNSPECIFIED = 0;
    OPERATION_CODE_OK = 1;
    OPERATION_CODE_INVALID_ARGUMENT = 2;
    OPERATION_CODE_NOT_FOUND = 3;
    OPERATION_CODE_ALREADY_EXISTS = 4;
    OPERATION_CODE_UNAVAILABLE = 5;
    OPERATION_CODE_TIMEOUT = 6;
    OPERATION_CODE_INTERNAL_ERROR = 7;
    OPERATION_CODE_NOT_SUPPORTED = 8;
}

message OperationStatus {
    OperationCode code = 1;
    string message = 2;
}
```

只有 `OPERATION_CODE_OK` 表示成功。`UNSPECIFIED` 不得视为成功。

RPC 传输失败继续使用 brpc Controller 表示，不包装成普通业务状态。

---

## 11. WorkerPlugin 注册协议

文件：

```text
src/common/Protocol/WorkerPlugin/plugin_registration.proto
```

```proto
syntax = "proto3";

package dcp.worker.v1;

import "operation_status.proto";

// 迁移期仅供旧 HTTP 查询和展示使用，不参与 route_key 调度。
message PluginCompatibilityMetadata {
    string plugin_type = 1;
    int32 catalog_id = 2;
    string model_info = 3;
    repeated string algorithms = 4;
}

message RegisterPluginRequest {
    string route_key = 1;
    string plugin_id = 2;
    string instance_id = 3;
    string rpc_endpoint = 4;
    uint32 protocol_version = 5;
    string plugin_version = 6;
    string metadata_digest = 7;
    PluginCompatibilityMetadata compatibility_metadata = 8;
}

message RegisterPluginResponse {
    dcp.v1.OperationStatus status = 1;
    uint32 lease_ttl_ms = 2;
}

message RenewLeaseRequest {
    string plugin_id = 1;
    string instance_id = 2;
}

message RenewLeaseResponse {
    dcp.v1.OperationStatus status = 1;
    uint32 lease_ttl_ms = 2;
}

message UnregisterPluginRequest {
    string plugin_id = 1;
    string instance_id = 2;
}

message UnregisterPluginResponse {
    dcp.v1.OperationStatus status = 1;
}

service PluginRegistryService {
    rpc RegisterPlugin(RegisterPluginRequest) returns (RegisterPluginResponse);
    rpc RenewLease(RenewLeaseRequest) returns (RenewLeaseResponse);
    rpc UnregisterPlugin(UnregisterPluginRequest) returns (UnregisterPluginResponse);
}
```

内部协议采用协调升级，不保留旧 `RegisterModel` 线协议兼容。`compatibility_metadata` 是旧 HTTP
查询 Adapter 的迁移数据，不是旧 Proto 分支；新调度核心只能读取 `route_key`、实例身份和运行状态。

---

## 12. WorkerPlugin 运行协议

文件：

```text
src/common/Protocol/WorkerPlugin/plugin_runtime.proto
```

```proto
syntax = "proto3";

package dcp.plugin.v1;

import "google/protobuf/struct.proto";
import "operation_status.proto";

enum ExecutionState {
    EXECUTION_STATE_UNSPECIFIED = 0;
    EXECUTION_STATE_PENDING = 1;
    EXECUTION_STATE_RUNNING = 2;
    EXECUTION_STATE_SUCCEEDED = 3;
    EXECUTION_STATE_FAILED = 4;
}

message PluginHandshakeRequest {
    uint32 protocol_version = 1;
    string expected_plugin_id = 2;
    string expected_instance_id = 3;
    string expected_plugin_version = 4;
    string expected_metadata_digest = 5;
}

message PluginHandshakeResponse {
    dcp.v1.OperationStatus status = 1;
    uint32 protocol_version = 2;
    string plugin_id = 3;
    string instance_id = 4;
    string plugin_version = 5;
    string metadata_digest = 6;
}

message CalculateExecutionRequest {
    string plugin_id = 1;
    string instance_id = 2;
    string payload_json = 3;
}

message CalculateExecutionResponse {
    dcp.v1.OperationStatus status = 1;
    google.protobuf.Struct result = 2;
}

message StartExecutionRequest {
    string job_id = 1;
    string plugin_id = 2;
    string instance_id = 3;
    string payload_json = 4;
}

message StartExecutionResponse {
    dcp.v1.OperationStatus status = 1;
}

message GetExecutionRequest {
    string job_id = 1;
    string plugin_id = 2;
    string instance_id = 3;
}

message GetExecutionResponse {
    dcp.v1.OperationStatus status = 1;
    string job_id = 2;
    ExecutionState state = 3;
    uint32 progress_percent = 4;
    google.protobuf.Struct result = 5;
}

message PluginHealthCheckRequest {}

message PluginHealthCheckResponse {
    dcp.v1.OperationStatus status = 1;
}

service PluginRuntimeService {
    rpc Handshake(PluginHandshakeRequest) returns (PluginHandshakeResponse);
    rpc CalculateExecution(CalculateExecutionRequest) returns (CalculateExecutionResponse);
    rpc StartExecution(StartExecutionRequest) returns (StartExecutionResponse);
    rpc GetExecution(GetExecutionRequest) returns (GetExecutionResponse);
    rpc HealthCheck(PluginHealthCheckRequest) returns (PluginHealthCheckResponse);
}
```

### 12.1 StartExecution 幂等规则

Plugin 使用 `job_id` 作为 Execution 主键。

第一次请求：

- 校验 `plugin_id` 和 `instance_id`。
- 校验 payload 为 JSON object。
- 保存 payload 摘要。
- 建立 PENDING ExecutionRecord。
- 启动后台执行。
- 返回 OK。

重复请求：

- `plugin_id`、`instance_id` 和 payload 摘要全部相同：返回已有 Execution，不能重复启动。
- 任一字段不同：返回 `ALREADY_EXISTS`。

### 12.2 当前同步算法 Adapter

当前算法 ABI 只有阻塞式 Execute。

Plugin Runtime 使用后台执行 Adapter 包装现有算法：

```text
PENDING -> RUNNING -> SUCCEEDED/FAILED
```

当前进度只保证：

```text
PENDING/RUNNING：0
SUCCEEDED/FAILED：100
```

未来算法 ABI 提供真实进度时，可更新 `progress_percent`，不改变 RPC 接口。

---

## 13. MasterWorker 执行协议

文件：

```text
src/common/Protocol/MasterWorker/worker_execution.proto
```

```proto
syntax = "proto3";

package dcp.v1;

import "google/protobuf/struct.proto";
import "operation_status.proto";

enum JobState {
    JOB_STATE_UNSPECIFIED = 0;
    JOB_STATE_PENDING = 1;
    JOB_STATE_RUNNING = 2;
    JOB_STATE_SUCCEEDED = 3;
    JOB_STATE_FAILED = 4;
}

message StartTaskRequest {
    string job_id = 1;
    string route_key = 2;
    string payload_json = 3;
}

message StartTaskResponse {
    OperationStatus status = 1;
}

message GetTaskRequest {
    string job_id = 1;
}

message GetTaskResponse {
    OperationStatus status = 1;
    string job_id = 2;
    JobState state = 3;
    uint32 progress_percent = 4;
    google.protobuf.Struct result = 5;
    string error_message = 6;
}

message CalculateTaskRequest {
    string route_key = 1;
    string payload_json = 2;
}

message CalculateTaskResponse {
    OperationStatus status = 1;
    google.protobuf.Struct result = 2;
}

service WorkerExecutionService {
    rpc StartTask(StartTaskRequest) returns (StartTaskResponse);
    rpc GetTask(GetTaskRequest) returns (GetTaskResponse);
    rpc CalculateTask(CalculateTaskRequest) returns (CalculateTaskResponse);
}
```

Master 不向 Worker 发送 `plugin_id` 或 `instance_id`。

`CalculateTask` 是同步计算专用调用，不创建 Master Job、Worker TaskBinding 或 Plugin ExecutionRecord。

---

## 14. MasterWorker 控制协议

在现有 Worker 控制协议身份模型上增加 route 和负载字段。

必须保留：

- `endpoint`。
- `worker_instance_id`。
- 快照 `revision`。
- `master_epoch`。
- `accepted_revision`。
- Worker 注册和注销。

核心消息：

```proto
message ReportWorkerSnapshotRequest {
    string endpoint = 1;
    string worker_instance_id = 2;
    uint64 revision = 3;
    repeated string supported_route_keys = 4;
    uint32 active_tasks = 5;
    uint32 max_tasks = 6;

    repeated LegacyPluginRoute legacy_plugin_routes = 7;
    repeated PluginInfo compatibility_plugins = 8;
}

message LegacyPluginRoute {
    string plugin_id = 1;
    string route_key = 2;
}

message ReportWorkerSnapshotResponse {
    OperationStatus status = 1;
    string master_epoch = 2;
    uint64 accepted_revision = 3;
}
```

`legacy_plugin_routes` 只服务旧 HTTP plugin_id 路由，禁止新的 Job 核心使用。

`compatibility_plugins` 暂时承载旧 HTTP 的插件、模型和算法查询描述；新 route 调度只读取
`supported_route_keys` 与负载字段。旧 HTTP 删除后与 `legacy_plugin_routes` 一并清理。

旧 HTTP 接口删除后，下一次内部协调升级删除该字段。

### 14.1 Job 状态事件

Worker 将 Plugin Execution 状态映射为 Master Job 状态并上报：

```proto
message ReportJobEventRequest {
    string endpoint = 1;
    string worker_instance_id = 2;
    string job_id = 3;
    uint64 event_revision = 4;
    JobState state = 5;
    uint32 progress_percent = 6;
    google.protobuf.Struct result = 7;
    string error_message = 8;
}

message ReportJobEventResponse {
    OperationStatus status = 1;
    uint64 accepted_revision = 2;
}
```

Master 只接受当前绑定 Worker 实例发送的事件。

同一 Job 的 `event_revision` 必须单调递增。重复或旧事件不得覆盖新状态。

---

## 15. 注册和 Handshake 流程

注册流程：

```text
Plugin -> Worker RegisterPlugin
    -> 校验 route_key
    -> 校验 plugin_id
    -> 校验 instance_id UUID
    -> 校验 rpc_endpoint 和 endpoint 白名单
    -> 校验协议版本和字段长度
    -> Worker 反连 Plugin Handshake
    -> 核对 plugin_id
    -> 核对 instance_id
    -> 核对 protocol_version
    -> 核对 plugin_version
    -> 核对 metadata_digest
    -> 原子写入 PluginRegistry 全部索引
    -> 设置 lease_expires_at
    -> 实例进入 READY
    -> 返回 lease_ttl_ms
```

Handshake 失败时：

- 不写实例索引。
- 不写 route 索引。
- 不刷新旧租约。
- 不贡献 `supported_route_keys`。
- 返回明确错误状态。

相同 `instance_id` 重复注册时，以下字段必须全部一致：

```text
route_key
plugin_id
rpc_endpoint
protocol_version
plugin_version
metadata_digest
```

全部一致时视为幂等注册并刷新租约；任一不一致时返回 `ALREADY_EXISTS`。

不能持有 PluginRegistry 锁执行 Handshake RPC。

---

## 16. Worker PluginRegistry

### 16.1 数据结构

```cpp
enum class PluginState
{
    kReady,
    kUnavailable,
};

struct PluginInstance
{
    std::string routeKey;
    std::string pluginId;
    std::string instanceId;
    std::string rpcEndpoint;
    std::uint32_t protocolVersion = 0;
    std::string pluginVersion;
    std::string metadataDigest;
    PluginState state = PluginState::kReady;
    std::chrono::steady_clock::time_point leaseExpiresAt;
    std::uint32_t consecutiveHealthFailures = 0;
};
```

索引：

```text
instance_id -> PluginInstance
route_key -> instance_id 集合
```

`legacy_plugin_routes` 在生成快照时从实例表按需聚合，不为旧 HTTP 兼容增加运行时索引。

若同一 `plugin_id` 同时对应多个 `route_key`，Master 将该旧插件标识记为歧义。旧 HTTP plugin_id 请求返回
`ALREADY_EXISTS`，新 route_key 接口不受影响。

### 16.2 原子不变量

以下操作必须在同一写锁内更新全部索引：

- 注册。
- 注销。
- 租约过期清理。
- 实例驱逐。

任何时刻不得出现：

```text
route 索引引用不存在的 instance_id
实例已删除但 plugin/route 索引仍保留
同一 instance_id 对应两组身份字段
```

### 16.3 并发原语

Worker RPC 运行在 bthread 环境，优先使用：

```text
bthread::Mutex
bthread_rwlock_t
bthread RAII Guard
```

不直接引入 `std::shared_mutex`。

不能持锁执行：

- Handshake。
- StartExecution。
- GetExecution。
- HealthCheck。
- 状态事件回调。

### 16.4 实例选择

第一版采用按 `route_key` 的 round-robin。

候选实例必须满足：

```text
state == READY
&& lease_expires_at > now
```

选择后复制 `plugin_id`、`instance_id` 和 endpoint 快照，释放锁后再发 RPC。

### 16.5 后台存活任务

Worker 使用一个可中断、可 join 的后台 bthread 执行两类任务：

```text
每 1 秒：回收 lease_expires_at <= now 的实例
每 30 秒：对租约有效实例执行反向 HealthCheck
```

后台任务停止顺序：先设置停止标志并唤醒等待，再 join bthread，最后销毁 PluginRegistry 和 Channel。

健康探测不得持有 PluginRegistry 锁发 RPC。RPC 返回后使用 `instance_id` 和 endpoint 快照进行条件更新或驱逐，
避免旧探测结果删除随后注册的新实例。

---

## 17. Worker 能力快照

`supported_route_keys` 从当前 READY 且租约有效的实例实时聚合。

以下事件增加快照 revision 并触发上报：

- 某个 route 出现第一个有效实例。
- 某个 route 失去最后一个有效实例。
- `active_tasks` 变化。
- `max_tasks` 配置变化。
- Worker 启动或重新注册 Master。

无论 revision 是否变化，Worker 默认每 10 秒向 Master 上报一次完整快照。周期快照同时承担 Worker 会话续租，
不增加独立 `RenewWorker` RPC。

快照仍按当前 `worker_instance_id + revision + master_epoch` 规则拒绝旧数据。

Master 默认只使用 45 秒内更新的 Worker 快照参与调度。过期快照必须在选择路径立即排除；后台物理清理可以延后，
但不能影响可用性判断。

Master 路由目录：

```text
route_key -> 当前可用 Worker 集合
```

Worker 选择至少考虑：

```text
快照新鲜度
active_tasks < max_tasks
当前是否支持 route_key
排除本次已失败的 endpoint
```

### 17.1 Worker 注册与 Plugin 注册的差异

两者共用“进程实例身份 + 周期存活信号 + 超时失效”的会话原则，但不共用注册协议：

| 项目 | Worker → Master | Plugin → Worker |
|------|-----------------|-----------------|
| 会话身份 | `endpoint + worker_instance_id` | `plugin_id + instance_id` |
| 周期存活信号 | 完整 Worker 快照 | `RenewLease` |
| 状态版本 | `revision + master_epoch` | 无 revision；Worker 重启后重新注册 |
| 反向验证 | 调度 RPC 和快照新鲜度 | 注册前 Handshake + 周期 HealthCheck |
| 失效条件 | 快照超过 45 秒未更新 | 租约过期或连续两次 HealthCheck 失败 |

Worker 快照包含会变化的 route 和负载信息，因此以周期全量快照同时完成同步和续租。Plugin 续租只更新单实例租约，
不能携带或覆盖注册身份字段。

---

## 18. Job 和 Execution 流程

### 18.1 Master JobRecord

```cpp
struct JobRecord
{
    std::string jobId;
    std::string routeKey;
    std::string workerEndpoint;
    std::string workerInstanceId;
    JobState state = JobState::kPending;
    std::uint32_t progressPercent = 0;
    google::protobuf::Struct result;
    std::string errorMessage;
    std::uint64_t acceptedEventRevision = 0;
};
```

Master 是外部 Job 查询的权威来源。

当前 JobRecord 继续使用内存存储。Master 重启后任务恢复不在本次范围内。

### 18.2 Worker TaskBinding

```cpp
struct TaskBinding
{
    std::string jobId;
    std::string routeKey;
    std::string pluginId;
    std::string instanceId;
    std::string rpcEndpoint;
    JobState state = JobState::kPending;
    std::uint64_t nextEventRevision = 1;
};
```

Worker 必须在首次发送 `StartExecution` 前创建绑定。

一旦向某个实例发送 StartExecution，就不得因超时改选另一个实例。

若 StartExecution 响应不确定，Worker 使用相同 `job_id` 查询同一实例：

- Execution 存在：继续监控。
- Execution 不存在：将 Job 标记失败。
- 不允许选择另一个实例重新启动。

### 18.3 Plugin ExecutionRecord

```cpp
struct ExecutionRecord
{
    std::string jobId;
    std::string payloadDigest;
    ExecutionState state = ExecutionState::kPending;
    std::uint32_t progressPercent = 0;
    google::protobuf::Struct result;
    std::string errorMessage;
    std::chrono::steady_clock::time_point completedAt;
};
```

Plugin 必须设置：

- 最大并发 Execution 数。
- 最大等待队列长度。
- 最大 payload 大小。
- 终态 Execution 最大保留数量。
- 终态 Execution TTL。

### 18.4 创建异步 Job

```text
HTTP CreateJob
    -> Master 生成全局唯一 job_id
    -> Master 写入 PENDING JobRecord
    -> Master 根据 route_key 选择 Worker
    -> Master 记录 worker endpoint + worker_instance_id
    -> Master 调用 Worker StartTask
    -> Worker 选择 Plugin 实例
    -> Worker 写入 TaskBinding
    -> Worker 调用 Plugin StartExecution
    -> Plugin 幂等创建 ExecutionRecord
    -> Worker 启动监控 bthread
    -> Master 返回 job_id
```

若 Worker 在任务被接受前返回确定失败，Master 将 Job 标记失败，不进行跨 Worker 重试。

### 18.5 状态监控

Worker 对活动 Execution 周期性调用 `GetExecution`。

只有状态或进度变化时才向 Master 上报事件，终态事件必须携带结果或错误。

Master 收到事件后校验：

```text
job_id 存在
worker_endpoint 与绑定一致
worker_instance_id 与绑定一致
event_revision > accepted_event_revision
Job 尚未进入终态
```

终态不可逆：

```text
SUCCEEDED/FAILED 不得回到 RUNNING/PENDING
```

### 18.6 故障处理

Plugin 租约过期：

- Worker 从 route 候选池删除实例。
- Worker 将绑定该实例的非终态 Job 标记失败。
- Worker 向 Master 上报 FAILED。

Plugin 查询 RPC 连续失败：

- 达到配置阈值后驱逐实例。
- 将相关 Job 标记失败。

Worker 快照过期或 Worker 实例被替换：

- Master 从 route 目录删除 Worker。
- 绑定旧 Worker 实例的非终态 Job 标记失败。

Master、Worker 和 Plugin 重启恢复不在本次范围内，不得在文档或接口中暗示任务可恢复。

---

## 19. 同步计算

同步接口不创建外部可查询 `job_id`。

内部仍生成唯一 `request_id`，并通过现有同步 Execute Adapter 执行：

```text
HTTP Calculate
    -> Master 根据 route_key 选择 Worker
    -> Worker 根据 route_key 选择 Plugin
    -> Plugin 同步执行
    -> Struct result 原路返回
```

同步和异步共享：

- route_key 校验。
- Worker 路由目录。
- PluginRegistry 实例选择。
- payload 大小校验。
- JSON 结果转换。

同步接口不进入异步 ExecutionStore，不提供进度查询。

---

## 20. HTTP 接口与兼容

### 20.1 新接口

```http
POST /api/dcp/v1/plugins/{route_key}/calculate
POST /api/dcp/v1/plugins/{route_key}/jobs
GET  /api/dcp/v1/jobs/{job_id}
```

示例：

```text
/api/dcp/v1/plugins/model/0/calculate
    -> route_key = model/0

/api/dcp/v1/plugins/model/0/jobs
    -> route_key = model/0

/api/dcp/v1/jobs/job-123
    -> job_id = job-123
```

Gateway 必须检查 HTTP method：

```text
Calculate/CreateJob：只接受 POST
GetJob：只接受 GET
```

### 20.2 保留的旧接口

继续注册当前路由：

```text
/api/dcp/v1/plugins/*/jobs/calculate
/api/dcp/v1/plugins/*/jobs/submit
/api/dcp/v1/jobs/calculate
/api/dcp/v1/jobs/submit
/api/dcp/v1/jobs/status
```

旧请求转换规则：

```text
旧 Body id
    -> 严格校验非负 int32
    -> route_key = model/<id>

旧 plugin_id
    -> 查询 LegacyPluginRoute Adapter
    -> 转换为 route_key
```

新旧入口最终调用：

```cpp
CalculateByRoute(routeKey, payloadJson);
CreateJobByRoute(routeKey, payloadJson);
GetJobById(jobId);
```

禁止为旧 HTTP 接口维护第二套调度和执行实现。

### 20.3 HTTP JSON

请求 Body 必须是 JSON object，并以原始字符串传入内部协议。

结果通过 `google.protobuf.Struct` 序列化为 JSON object。

HTTP Adapter 负责将 OperationStatus 映射为 HTTP status code。

---

## 21. Proto 和 CMake 构建

Proto 文件移动后必须同步更新：

- `src/common/CMakeLists.txt` 的 proto 文件列表。
- protoc import root。
- 生成目录。
- `dcp_protocol` 源文件列表。
- 所有 `#include "*.pb.h"`。
- Master 独立北向 Proto target。
- 测试 target 依赖。
- 安装规则。

依赖方向：

```text
dcp_protocol
    <- master
    <- worker
    <- plugins
    <- standalone
```

禁止：

```text
common -> master
common -> worker
worker -> master_core
Plugin Runtime -> Master 业务实现
```

---

## 22. 分阶段实施

每个阶段必须满足：

1. 增加或更新本阶段行为测试。
2. 运行 clang-format 格式化修改的 C++ 文件。
3. 构建无新增未评估警告。
4. 执行 `./scripts/build.sh debug`。
5. 执行 `./scripts/run_tests.sh`。
6. 检查 diff 不包含无关修改。

### 阶段 0：基线和特征测试

只增加测试，不改变生产行为。

完成：

- 固化当前新旧 HTTP 路由行为。
- 固化当前注册、Handshake、续租和快照行为。
- 固化同步与异步 Job 查询行为。
- 记录内部 Proto 协调升级约束。

重点测试：

- HTTP raw payload 解析。
- bRPC wildcard 的 `unresolved_path()`。
- Worker 快照 stale/revision/master_epoch。
- Plugin 注册失败不污染注册表。

### 阶段 1：Common 基础能力

完成：

- 增加 `operation_status.proto`。
- 增加共享 `IsValidRouteKey`。
- 增加 route key 和 UUID 校验测试。
- 增加 YamlReader，不删除 AppConfig。
- 更新 CMake 生成新 Proto。

本阶段不切换任何运行协议。

### 阶段 2：新 WorkerPlugin 协议和 Plugin Execution

新旧源码协议暂时同时编译，部署仍使用完整协调升级。

完成：

- 增加 PluginRegistryService 新消息和 RPC。
- 增加新版 Handshake、StartExecution、GetExecution。
- 实现 Plugin ExecutionStore。
- 使用后台 Adapter 包装当前同步算法 ABI。
- 实现 StartExecution 幂等。
- 实现终态结果保留与淘汰。
- 改造 RegistrationSession 使用 `instance_id` 续租。

重点测试：

- 相同 job_id 重复 Start 只执行一次。
- 相同 job_id 不同 payload 返回冲突。
- instance/plugin 身份不匹配。
- JSON 输入和 Struct 输出。
- Execution 并发与队列上限。
- Execution 终态 TTL 清理。

### 阶段 3：Worker 多实例 PluginRegistry

完成：

- 以 `instance_id` 为主键重构 PluginRegistry。
- 增加 route 索引。
- 删除 Worker 内 `generation/lease_token` 逻辑。
- 注册前执行新版 Handshake。
- 实现主动续租和过期清理。
- 保留 Worker 反向 HealthCheck，并改为连续两次失败后条件驱逐。
- HealthCheck 成功不刷新租约。
- 实现 round-robin 实例选择。
- 保留 endpoint 白名单。

重点测试：

- 相同 plugin_id 多实例注册。
- 重复注册幂等。
- 重复 instance_id 身份冲突。
- 并发注册不破坏索引。
- 续租、注销和过期清理。
- 单次 HealthCheck 失败不驱逐，连续两次失败驱逐。
- 旧 HealthCheck 结果不能驱逐新注册实例。
- Handshake 失败无副作用。
- route 最后实例消失。

### 阶段 4：Worker 执行协调和能力快照

完成：

- 实现 StartTask/GetTask。
- 建立 `job_id -> TaskBinding`。
- 启动 Execution 监控 bthread。
- 实现状态变化上报。
- 在现有快照加入 supported routes 和负载。
- 保留 endpoint、worker instance、revision 和 master epoch。
- 保留每 10 秒完整快照上报，作为 Worker 会话隐式续租。
- Master 只调度 45 秒内更新的 Worker 快照。
- 临时上报 legacy plugin route 映射。

重点测试：

- StartTask 绑定固定实例。
- 不确定响应只查询原实例。
- 不跨实例重复启动 Job。
- Plugin 租约过期导致 Job 失败。
- 事件 revision 单调。
- route 和负载快照变化。
- revision 不变的周期快照刷新 Worker 新鲜度。
- 超过 snapshot TTL 的 Worker 不参与调度。

### 阶段 5：Master RouteDirectory 和 Job 投影

完成：

- WorkerDirectory 增加 route 索引。
- Master 按 route 和负载选择 Worker。
- JobRecord 绑定 worker endpoint 和 instance。
- 接收并校验 Job 状态事件。
- 保存终态 Struct 结果。
- Worker 失效时结束绑定 Job。
- 新 Job 核心不依赖 plugin_id。

重点测试：

- route 不存在返回 NOT_FOUND。
- 所有 Worker 满载返回 UNAVAILABLE。
- stale Worker 快照不替换当前状态。
- 旧 Worker 实例事件被拒绝。
- 旧 event revision 被拒绝。
- Job 终态不可逆。

### 阶段 6：HTTP 新接口和旧接口 Adapter

完成：

- 增加新 Calculate/CreateJob/GetJob 路由。
- 保留全部当前 HTTP 路由。
- 旧 catalog id 转换为 route key。
- 旧 plugin_id 通过 LegacyPluginRoute 转换。
- 新旧入口调用同一内部核心。
- 校验 HTTP method 和 route key。
- 统一 OperationStatus 到 HTTP status 映射。

重点测试：

- 单段和多段 route key。
- 新同步接口。
- 新异步创建和查询。
- 所有旧路由兼容。
- 旧 id/plugin_id 与新 route 的等价行为。
- 非法 JSON、非法 route 和错误 HTTP method。

### 阶段 7：内部协议切换和清理

完成：

- 所有 Master/Worker/Plugin/Standalone 调用方切换到新内部 Proto。
- 删除旧 RegisterModel、ExecuteJob 和旧 Plugin Execute 源码接口。
- 删除 `generation/lease_token` 字段和实现。
- 更新相关文档和测试 fixture。
- 明确发布包必须整体协调升级。

本阶段完成后执行真实进程链路验证：

```text
Master + Worker + 两个同 route Plugin 实例
Standalone + Plugin
Plugin 租约过期
Worker 重启后重新注册
同步计算
异步创建、运行和查询
```

### 阶段 8：配置下沉和 Common 目录整理

完成：

- Master/Worker/Standalone/Plugin 配置类型下沉到所属模块。
- 各模块的 `*Config.cpp` 使用 YamlReader 构建类型化 AppOptions。
- Main 只选择配置文件并调用所属模块的配置 Adapter。
- App 不直接读取 YAML。
- 删除 Common AppConfig 和 ConfigLoader。
- 移动 UUID、Log 和 Protocol 文件。
- 更新 CMake、include 和文档。

重点测试：

- 各 App 默认值。
- YAML 类型错误和缺失字段。
- 配置业务校验。
- 测试可直接构造 AppOptions，无文件系统依赖。

### 阶段 9：全链路验收

执行：

```bash
./scripts/build.sh debug
./scripts/run_tests.sh
./scripts/run_tests.sh --suite common
./scripts/run_tests.sh --suite master
./scripts/run_tests.sh --suite worker
./scripts/run_tests.sh --suite plugin
./scripts/run_tests.sh --suite integration
./scripts/run_tests.sh --suite system
```

检查：

- x86_64 构建。
- aarch64 构建条件未被破坏。
- Standalone 继续复用 Master Job 和 Worker 路由逻辑。
- CMake install/package 规则。
- 无新增编译警告。
- HTTP 新旧路由均通过。

---

## 23. 完成标准

身份与租约：

- `plugin_id` 保持稳定插件身份。
- `instance_id` 唯一表示进程生命周期。
- 不再存在 `generation` 和 `lease_token`。
- Plugin 使用 `instance_id` 主动续租。
- Worker 周期回收过期租约并主动探测 Plugin Runtime。
- HealthCheck 不延长租约，连续失败按阈值条件驱逐。
- 过期实例原子退出全部索引。

路由：

- Master 只使用 `route_key` 选择 Worker。
- Worker 使用 `route_key` 选择实例。
- 同 route 支持多个 Plugin 实例。
- Master 新 Job 核心不知道 Plugin endpoint 和 instance。

执行：

- 同步请求直接返回 Struct JSON 结果。
- 异步 Job 由 Master 管理外部生命周期。
- Plugin 管理真实 Execution 状态。
- Worker 固定 `job_id -> instance_id` 绑定。
- 同一 job_id 不会重复启动 Execution。
- 当前不发生跨实例自动重试。

协议与 HTTP：

- 内部 Proto 使用协调升级。
- Worker 快照保留现有实例身份和 revision 语义。
- Worker 周期完整快照承担对 Master 的隐式续租，不存在 `RenewWorker`。
- 注册成功前完成反向 Handshake。
- 新 HTTP 路由可用。
- 当前全部旧 HTTP 路由仍可用。
- 新旧 HTTP 进入同一执行核心。

工程验证：

- 每阶段测试通过。
- 全量构建和测试通过。
- clang-format 已执行。
- 无未评估新增警告。
- 文档、CMake 和运行脚本与最终目录一致。
