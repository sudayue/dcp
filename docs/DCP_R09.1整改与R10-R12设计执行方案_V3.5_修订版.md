# DCP R09.1 整改与 R10～R12 设计执行方案（V3.5 修订版）

> **正式设计合同**：V3.5 修订版（继承 V3.5 主体设计，仅补充 HTTP golden、RuntimeDb owner/type 映射与离线依赖闭包表述）  
> **instance_id 命名修订**：最终 runtime fencing 字段保持 `instance_id/instanceId`；其语义是一次进程启动的不可复用实例标识。文中历史施工步骤里的 `session_id` 改名描述不再作为最终命名合同。
> **当前代码基线**：`dcp.081601.tar.gz`  
> **当前 HEAD**：`60f1f49`（R09：删除旧执行协议与状态机）  
> **当前阶段判定**：R00～R08 主体完成；R09 核心执行链完成；当前执行 V3.5 的 R09.1 收口  
> **本方案目标**：先完成 R09.1 合同收口，再进入 R10～R12；全过程保持每个提交可编译、可回归、无运行时双权威  

---

# 0. V3.5 相对 V3.4 的最终收口

本修订版不改变 V3.5 的阶段划分、接口方向和实施顺序，只补充 4 个执行合同细节：

```text
1. /plugins JSON golden 固定 protobuf JSON 形态
2. stale RuntimeDb owner PID 明确仅指 runtime_meta.owner_pid
3. RuntimeDb PluginType 文本映射统一复用 PluginTypeName()/ParsePluginType()
4. Offline verify 静态覆盖 requires + test_requires，最终由 fresh Conan home + --no-remote 验证完整依赖图
```


V3.5 不改变已经确认的总体架构，只把 V3.5 终审发现的 12 个执行缺口全部落到具体文件、接口、Schema 和测试。

本版新增/修正：

```text
1. master_http.proto 引用 common_v2.proto 的 protoc include、generated header、
   CMake target/link/build-order 依赖全部固定

2. Worker OFFLINE 时明确：
       UPDATE worker_runtime = OFFLINE
       DELETE plugin_runtime WHERE worker_endpoint = ?
   ON DELETE CASCADE 只做完整性兜底，不承担正常 offline 语义

3. RuntimeDb 最终 worker_runtime Schema 一次冻结
       删除 worker_instance_id
       删除 active_tasks
       删除 max_tasks
       保留 projection_sequence 仅作锁外投影 stale-write fencing

4. Plugin name 冲突明确为当前已存在 invariant
       不重复实现
       只补 regression test

5. C09.1-02 legacy metadata feeder 写权限收紧
       只允许补 legacy metadata
       禁止改变 identity/session/liveness/ticket

6. WorkerAppLifecycleTest 纳入 snapshotInterval → heartbeatInterval 清单

7. Standalone plugin heartbeat timeout 配置/默认值/测试纳入 30s→15s 检查

8. MasterConfig 精确路径固定为 src/master/App/MasterConfig.cpp
       配置读取、字段赋值、合法性校验同步删除 legacy Snapshot TTL

9. C09.1-03 同提交改写 dcpctl logical Plugin SQL/内存数据模型
       不再按 Plugin PID/rpc_endpoint 匹配 RuntimeDb

10. R10 显式保留现有 legacy HTTP：
        POST /api/dcp/v1/jobs/calculate
        GET  /api/dcp/v1/jobs/status

11. plugin_runtime 不增加 status 列
        AVAILABLE 由 logical projection 行存在性推导

12. verify.sh 删除“14 个 source cache”数量硬编码
        依赖闭包从 conanfile.py requires 推导
        禁止简单 14 → 15
```

V3.5 继续坚持：

```text
/plugins
    = 唯一 Plugin discovery HTTP

/algorithms
/models
    = 删除

Plugin identity
    = type + subtype + id

Plugin runtime
    = endpoint + instance_id

Worker runtime
    = endpoint + instance_id

Calculate
    = success + data + message

message
    = 只用于人类诊断
    ≠ 机器协议

RuntimeDb
    = best-effort 运维投影
    ≠ 业务权威
    ≠ restart recovery authority
```

---

# 1. 当前阶段最终判定

当前不能直接进入 R10。

正式进度定义为：

```text
R00～R08                     Completed
R09 核心执行链               Completed
R09.1 V3.5 合同收口          Current
R10 cpp-httplib HTTP         Pending
R11 RuntimeDb / dcpctl       Pending
R12 Feature Enable / Release Pending
```

当前已经正确完成的核心主线：

```text
HTTP
  ↓
JobService
  ↓
WorkerService::Reserve
  ↓
Worker.Calculate
  ↓
Plugin.Calculate
  ↓
Executor
```

当前仍需收口的是：

```text
旧 discovery / metadata 链
旧 v1 Plugin 注册权威
旧 Worker Snapshot 权威
/algorithms
/models
capabilities
model_info_json
instance_id 命名
message 字符串机器协议
RuntimeDb 旧实例级投影
cpp-httplib 离线依赖闭包
heartbeat 默认值不一致
```

---

# 2. 最终架构合同

## 2.1 Plugin 逻辑身份

```text
PluginKey = (type, subtype, id)
```

公共协议：

```proto
message Plugin
{
    enum Type
    {
        UNSPECIFIED = 0;
        MODEL = 1;
        HOST = 2;
    }

    int64 id = 1;
    Type type = 2;
    string subtype = 3;
    string name = 4;
}
```

`name`：

```text
展示字段
不参与 identity
不参与 route key
```

---

## 2.2 Plugin runtime

```text
Plugin runtime address  = endpoint
Plugin runtime fencing  = instance_id
```

`instance_id`：

```text
Plugin 每次启动生成一次
仅用于 Worker↔Plugin runtime fencing
不进入 PluginKey
不进入 route key
不进入 Master
不进入 RuntimeDb
不进入 plugin.db
不进入 HTTP
```

---

## 2.3 Worker runtime

```text
Worker runtime = endpoint + instance_id
```

`instance_id` 只用于：

```text
RegisterWorker
WorkerHeartbeat
ReportPlugins
旧 instance fencing
```

---

## 2.4 Calculate

Master→Worker、Worker→Plugin 均固定：

```text
success + data + message
```

语义：

```text
Controller::Failed()
    = RPC transport failure

success=false
    = 对端已处理，但计算失败
    = message 只做诊断

success=true
    = data 为结果
```

禁止：

```cpp
if (response.message() == "...") {
    // 机器分支
}
```

不增加：

```text
CalculateCode
通用 OperationCode
```

---

# 3. 北向 HTTP 最终收敛

唯一 Plugin 查询入口：

```http
GET /api/dcp/v1/plugins
```

明确删除：

```http
GET /api/dcp/v1/algorithms
GET /api/dcp/v1/models
```

因此同步删除：

```text
capabilities
model_info_json
modelInfoJson
ModelMetadata
ModelDescriptor
AlgorithmAvailability
ListAlgorithms
ListModels
```

`/plugins` 只返回逻辑 Plugin：

```text
type
subtype
id
name
```

数据来源：

```text
Worker ReportPlugins
    ↓
Master WorkerService 当前逻辑 Plugin 集合
    ↓
GET /api/dcp/v1/plugins
```

不引入：

```text
PluginInfo
ReportedPlugin
ModelMetadata
```

### 解决方案逻辑

旧 `/algorithms` 的唯一消费者需要 `capabilities`。

旧 `/models` 的唯一消费者需要 `model_info_json`。

既然两个 HTTP consumer 都明确删除，继续把这些字段从：

```text
Plugin → Worker → Master
```

跨进程传播已经没有真实消费者。

因此正确处理是：

```text
删 consumer
→ 删 projection
→ 删协议字段
```

而不是重新包装成新类型。

---

# 4. R09.1 当前必须解决的问题

R09.1 只解决当前代码与 V3.5 的偏差，不提前实现 R10 的 cpp-httplib HttpServer。

V3.5 将 R09.1 固定为 6 个可独立构建、测试、提交的小阶段：

```text
C09.1-01  DiscoveryContractCleanup
C09.1-02  PluginRegistrationV2Authoritative
C09.1-03  RuntimeProjectionCutover
C09.1-04  WorkerMasterV2Only
C09.1-05  CalculateAndLifecycleCleanup
C09.1-06  OfflineDependencyClosure
```

顺序不能交换。

特别是：

```text
C09.1-03 必须先于 C09.1-04
```

因为：

```text
先让 v2 ReportPlugins 成为 RuntimeDb Plugin 投影来源
↓
再删除 legacy Snapshot
```

才能保证任一提交点：

```text
Master 内存
RuntimeDb
dcpctl status plugins
```

都没有中间断档。

每个提交必须：

```text
build
→ 阶段专项测试
→ Debug full
→ commit
```

关键提交额外：

```text
Release full
```

---

# 5. C09.1-01 — DiscoveryContractCleanup

## 5.1 目标

C09.1-01 只收敛 **Master 北向 discovery consumer**。

最终：

```text
GET /api/dcp/v1/plugins
    = 唯一 Plugin 查询入口

/api/dcp/v1/algorithms
/api/dcp/v1/models
    = 删除
```

本提交明确不删除 Worker 侧 legacy metadata producer/storage。

---

## 5.2 删除旧 HTTP discovery

删除：

```text
src/master/Protocol/master_http.proto
    ListAlgorithms
    ListAlgorithmsRequest
    ListAlgorithmsResponse
    AlgorithmInfo

    ListModels
    ListModelsRequest
    ListModelsResponse
    ModelInfo
```

删除：

```text
src/master/Http/HttpGateway.h/.cpp
    ListAlgorithms
    ListModels
```

删除：

```text
src/master/Worker/WorkerService.h/.cpp
    ListAlgorithms
    ListModels
```

删除 Master 侧只服务旧 discovery 的：

```text
src/master/Worker/WorkerTypes.h
    ModelDescriptor
    AlgorithmAvailability
    以及只被 algorithms/models 消费的 capabilities/model metadata 字段
```

同步修改：

```text
src/master/App/MasterApp.*
src/master/Http/HttpGateway.*
test/master/integration/MasterHttpServiceTest.cpp
test/scripts/test_http_e2e.sh
test/scripts/test_standalone_e2e.sh
```

---

## 5.3 本阶段删除边界

C09.1-01 **不得**删除：

```text
src/worker/Plugin/PluginTypes.h
    PluginDescriptor
    RegisterPluginCommand
    PluginInstance
    contractDigest
    processId
    protocolVersion
    capabilities
    modelInfoJson

src/worker/Plugin/PluginRegistrationRpc.*
src/worker/Plugin/PluginService.*
    EnrichLegacyMetadata

src/worker/Plugin/PluginDirectory.*
    EnrichLegacyMetadata
    MergeCommandLocked
    HasDescriptorConflict

src/worker/Master/MasterSession.cpp
    CaptureLegacySnapshot
```

原因：

```text
C09.1-01 时 CaptureLegacySnapshot 仍在
它仍读取 Worker legacy metadata
```

所以规则写死：

```text
C09.1-01
    只删 Master discovery consumer

C09.1-02
    v2 注册切为权威，但 legacy metadata feeder 暂留

C09.1-04
    legacy Snapshot + feeder + storage 同提交删除
```

每个 commit 自己必须可编译、可测试。

---

## 5.4 `/plugins` 精确 Proto/RPC 合同

R10 前仍保留 brpc HTTP 壳，因此在：

```text
src/master/Protocol/master_http.proto
```

新增：

```proto
import "common_v2.proto";

message ListPluginsRequest {
}

message ListPluginsResponse {
    int32 code = 1;
    string message = 2;
    repeated dcp.common.v2.Plugin plugins = 3;
}

service MasterHttpService {
    rpc SubmitJob(JobRequest) returns (JobResponse);
    rpc Calculate(JobRequest) returns (JobResponse);
    rpc QueryJob(QueryJobRequest) returns (QueryJobResponse);
    rpc ListPlugins(ListPluginsRequest) returns (ListPluginsResponse);
}
```

不新增：

```text
PluginInfo Proto
ReportedPlugin
PluginView Proto
capabilities
model metadata
runtime endpoint
PID
session_id
```

### 5.4.1 `src/master/CMakeLists.txt` 必须同步修改

当前 Master 自己生成 `master_http.proto` 时只有：

```cmake
-I"${CMAKE_CURRENT_SOURCE_DIR}"
```

而 `common_v2.proto` 实际在：

```text
src/common/Protocol/Common/common_v2.proto
```

因此照旧配置直接：

```proto
import "common_v2.proto";
```

会编译失败。

C09.1-01 必须同步固定：

```cmake
set(DCP_COMMON_V2_PROTO
    "${PROJECT_SOURCE_DIR}/src/common/Protocol/Common/common_v2.proto")

add_custom_command(
    OUTPUT "${DCP_MASTER_HTTP_PROTO_SRC}" "${DCP_MASTER_HTTP_PROTO_HDR}"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/Protocol"
    COMMAND "${DCP_PROTOC_EXECUTABLE}" ${DCP_PROTOC_EXTRA_ARGS}
            --cpp_out "${CMAKE_CURRENT_BINARY_DIR}"
            -I"${CMAKE_CURRENT_SOURCE_DIR}"
            -I"${PROJECT_SOURCE_DIR}/src/common/Protocol/Common"
            "${DCP_MASTER_HTTP_PROTO}"
    DEPENDS
        "${DCP_MASTER_HTTP_PROTO}"
        "${DCP_COMMON_V2_PROTO}"
    COMMENT "Generating master_http.pb from master_http.proto"
)
```

并把 generated header/link 依赖接通：

```cmake
target_link_libraries(
    dcp_master_http_protocol
    PUBLIC
        dcp_protocol_common_v2
        protobuf::libprotobuf
)

add_dependencies(
    dcp_master_http_protocol
    dcp_protocol_common_v2
)
```

理由：

```text
protoc 阶段：
    必须找到 common_v2.proto

C++ 编译阶段：
    master_http.pb.cc 必须找到 common_v2.pb.h

链接阶段：
    必须链接 common_v2.pb.cc 生成的符号
```

不能只加一个 proto `-I` 就结束。

如果项目最终通过已有公共 proto helper 实现同等依赖，也可以复用 helper；
但必须满足以上三层依赖，不得改变语义。

---

## 5.5 HttpGateway 与 WorkerService

`HttpGateway` 固定新增：

```cpp
void ListPlugins(
    google::protobuf::RpcController* controller,
    const dcp::v1::ListPluginsRequest* request,
    dcp::v1::ListPluginsResponse* response,
    google::protobuf::Closure* done) override;
```

`kMasterRestfulMapping` 增加：

```text
/api/dcp/v1/plugins => ListPlugins
```

它与执行路由并存：

```text
/api/dcp/v1/plugins/*/calculate
/api/dcp/v1/plugins/*/jobs
```

`WorkerService` 固定提供：

```cpp
std::vector<PluginInfo> ListPlugins() const;
```

这里 `PluginInfo` 是现有 C++ 逻辑类型：

```text
PluginKey + name
```

不是新的 Proto 类型。

来源：

```text
v2 ReportPlugins 内存集合
```

聚合：

```text
按 PluginKey(type, subtype, id) 去重
同一 PluginKey 多 Worker 只输出一次
```

HTTP 业务查询禁止读取 RuntimeDb。

---

## 5.6 name 一致性：保持当前已有 invariant，只补测试

当前 `WorkerService::ApplyPluginReport()` 已经实现：

```text
单个 ReportPlugins 内：
    同 PluginKey 不同 name → reject

跨 Worker：
    同 PluginKey 不同 name → reject
```

因此 C09.1-01：

```text
不重新实现 name conflict
不把冲突仲裁搬进 ListPlugins
```

只补回归测试：

```text
ApplyPluginReport_NameConflictAcrossWorkersRejected
```

验证：

```text
Worker A:
    K + name=A
    accepted

Worker B:
    same K + name=B
    rejected

拒绝后：
    原合法状态不变
    ListPlugins() 仍返回 K/name=A
```

`ListPlugins()` 只处理合法控制面状态。

---

## 5.7 `/plugins` HTTP 测试

`MasterHttpServiceTest`：

```text
ListPlugins_Get
ListPlugins_Empty
ListPlugins_DeduplicateSamePluginKeyAcrossWorkers
```

验证响应只包含：

```text
id
type
subtype
name
```

### 5.7.1 `/plugins` JSON golden：R09.1 → R10 禁止变形

R09.1 仍通过 protobuf JSON 序列化输出：

```text
google::protobuf::util::MessageToJsonString(...)
```

当前 protobuf JSON 默认规则下：

```text
enum
    → 枚举名称字符串

int64
    → 十进制字符串
```

因此 `/plugins` 外部 JSON 合同固定为：

```json
{
  "id": "123",
  "type": "MODEL",
  "name": "bellhop"
}
```

Host：

```json
{
  "id": "7",
  "type": "HOST",
  "name": "demo-host"
}
```

golden 必须钉死：

```text
id
    = JSON string
    = "123"
    ≠ 123

type
    = "MODEL" / "HOST"
    ≠ 1 / 2
    ≠ "model" / "host"

subtype
    = 空时省略；非空时输出 string

name
    = string
```

**subtype 输出规则（R09.1 → R10 禁止变形）：**

```text
subtype 为空
    → JSON 中省略该字段

subtype 非空
    → 输出 string
    → 例如 {"id":"123","type":"MODEL","subtype":"acoustic","name":"bellhop"}

R10 cpp-httplib + nlohmann/json 手工构造
    → 同样省略空 subtype
    → 不得把 R09.1 省略的字段改成恒输出 ""
```

R10 切换到：

```text
cpp-httplib + nlohmann/json
```

后必须手工构造同样的 JSON 形态，不得顺手把：

```text
"MODEL" / "HOST"
```

改成：

```text
"model" / "host"
```

内部 `PluginTypeName()` 的：

```text
"model" / "host"
```

用于 route key、RuntimeDb TEXT 和内部日志，不是 `/plugins` 的外部 enum JSON 合同。

如果未来要改变 REST 表现，必须作为独立 API breaking/versioning 工作处理。

删除：

```text
ListAlgorithms_Get
ListModels_*
```

E2E：

```text
/plugins 正常
/algorithms 不存在
/models 不存在
```

同时必须有一次真实 target 构建验证：

```text
master_http.proto
    import common_v2.proto
    generated header
    static library link
```

不能只跑静态 grep。

---

## 5.8 退出条件

```text
[ ] /plugins 唯一 discovery HTTP
[ ] ListPluginsRequest/ListPluginsResponse/ListPlugins 符号固定
[ ] common_v2.proto protoc include 路径正确
[ ] dcp_master_http_protocol 链接 dcp_protocol_common_v2
[ ] generated common_v2.pb.h build order 已保证
[ ] /algorithms 删除
[ ] /models 删除
[ ] Master discovery 不再消费 legacy metadata
[ ] Worker legacy metadata producer/storage 仍保留到 C09.1-04
[ ] name conflict 现有 invariant regression test PASS
[ ] Debug full PASS
[ ] Release full PASS
```

---

# 6. C09.1-02 — PluginRegistrationV2Authoritative

## 6.1 目标

本阶段只把：

```text
v2 RegisterPlugin
```

切为唯一注册成功判据，并完成：

```text
Plugin instance_id fencing
Plugin registration ticket
```

legacy v1 注册暂时只作为：

```text
best-effort legacy metadata feeder
```

保留到 C09.1-04。

---

## 6.2 RegisterOnce 成功语义

当前：

```text
RegisterV2Once()
↓
legacy v1 RegisterPlugin
↓
v1 成功
↓
m_registered=true
```

改成：

```text
RegisterV2Once()
    失败 → 注册失败

RegisterV2Once()
    成功
        → m_registered=true
        → v2 runtime 已注册

随后：
    TryLegacyMetadataFeed()
        成功 → 仅补 legacy metadata
        失败 → WARN
             → 不改变 m_registered
             → 不删除 v2 runtime
             → 不触发重新注册
```

所以：

```text
legacy feeder
≠ 注册权威
≠ session owner
≠ liveness source
```

---

## 6.3 v2 runtime 标识命名：统一保留 `instance_id`

最终命名不再执行 `instance_id → session_id`。四个 v2 Proto 中的 7 个 runtime fencing 字段全部保持：

```text
instance_id
```

对应 C++ 统一使用：

```text
instanceId
```

真实分布仍为：

```text
src/common/Protocol/MasterWorker/master_control_v2.proto
    RegisterWorkerRequest.instance_id
    WorkerHeartbeatRequest.instance_id
    ReportPluginsRequest.instance_id
    = 3

src/common/Protocol/MasterWorker/worker_execution_v2.proto
    WorkerProbeResponse.instance_id
    = 1

src/common/Protocol/WorkerPlugin/plugin_registration_v2.proto
    RegisterPluginRequest.instance_id
    PluginHeartbeatRequest.instance_id
    = 2

src/common/Protocol/WorkerPlugin/plugin_runtime_v2.proto
    ProbeResponse.instance_id
    = 1
```

合计：

```text
3 + 1 + 2 + 1 = 7
```

语义严格限制为：

```text
一次进程启动生成的 runtime fencing token
```

不进入：

```text
PluginKey
route_key
HTTP
RuntimeDb
plugin.db
```

---

## 6.4 Plugin registration ticket

唯一承载：

```text
src/worker/Plugin/PluginRegistrationV2Rpc.h/.cpp
```

成员：

```cpp
using RegistrationTicket = std::uint64_t;

bthread::Mutex m_registrationMutex;
RegistrationTicket m_registrationSeq = 0;
std::unordered_map<std::string, RegistrationTicket> m_latestTicket;
```

删除：

```text
进程级 static registration mutex
```

事务：

```text
锁内：
    ticket = ++m_registrationSeq
    m_latestTicket[endpoint] = ticket

锁外：
    Probe(endpoint)

锁内：
    latestTicket[endpoint] != ticket
        → stale/no-op
    否则
        → commit
```

ticket：

```text
不进 Proto
不进 PluginKey
不进 PluginDirectory identity
不进 RuntimeDb
不进 Master
```

---

## 6.5 Plugin session fencing

所有可能延迟返回的状态修改使用：

```text
RuntimeToken = endpoint + instance_id
```

旧：

```text
heartbeat
Calculate transport failure
timeout cleanup
```

只能 Touch/Remove 自己捕获的 session。

---

## 6.6 legacy feeder 的严格写边界

当前 `EnrichLegacyMetadata()` 仍通过 `MergeCommandLocked()` 写同一个 v2 `PluginDirectory`，
并且当前实现还会刷新：

```text
heartbeatDeadline
```

以及在字段为空时修改：

```text
subtype
name
```

这在 C09.1-02 后禁止继续发生。

本阶段必须把 feeder 收窄为类似：

```cpp
MergeLegacyMetadataLocked(...)
```

只允许补：

```text
contractDigest
modelInfoJson
capabilities
processId
protocolVersion
```

只允许在：

```text
已经存在
且 endpoint/session 与当前 v2 runtime 完全匹配
```

时执行。

legacy feeder **禁止修改**：

```text
PluginKey.type
PluginKey.subtype
PluginKey.id
name

endpoint
session_id

heartbeatDeadline

registration ticket
route membership / endpoint owner
```

legacy 请求中的旧 `instance_id`：

```text
只允许用于确认它对应当前已验证 v2 session
不得创建 runtime
不得替换 runtime
不得延长 runtime 生命周期
```

所以必须删除当前 feeder 中类似：

```cpp
existing->second.heartbeatDeadline =
    Now() + m_options.heartbeatTimeout;
```

的行为。

`IsSameCommand()` 如果继续用于 feeder validation：

```text
只做“请求与当前 v2 runtime 是否对应”的只读校验
不能驱动 identity migration
```

`HasDescriptorConflict()`：

```text
不得因 feeder 而改变 v2 runtime
```

---

## 6.7 本阶段明确保留

为了让 C09.1-02～C09.1-03 仍可编译：

```text
PluginRegistrationRpc
EnrichLegacyMetadata
legacy metadata fields
CaptureLegacySnapshot 所需 storage
```

暂留。

但这些字段只服务：

```text
C09.1-04 前的 Snapshot 过渡
```

不再参与：

```text
v2 注册
session fencing
liveness
PluginKey
endpoint selection
Calculate
```

---

## 6.8 测试

必须新增/调整：

```text
v2 RegisterPlugin 成功即 m_registered=true

legacy feeder 失败：
    v2 runtime 保持 registered

legacy feeder 成功：
    允许补 legacy metadata

legacy feeder 不得：
    修改 subtype/name
    修改 endpoint/session
    刷新 heartbeatDeadline
    创建不存在的 runtime
    替换新 session

同 session 幂等
新 session 替换旧 session
旧 heartbeat 不刷新新 session
旧 Calculate failure 不删除新 session
旧 timeout 不删除新 session

S2 Probe 慢
S3 Probe 快并先提交
S2 返回后 stale/no-op
```

---

## 6.9 退出条件

```text
[ ] v2 RegisterPlugin 是唯一成功判据
[ ] Plugin ticket 在 PluginRegistrationV2Rpc
[ ] Probe 锁外
[ ] endpoint + instance_id fencing 生效
[ ] legacy feeder 只写 legacy metadata
[ ] legacy feeder 不修改 identity/session/liveness/ticket
[ ] 7 处 instance_id 字段及对应 C++ instanceId 命名一致
[ ] legacy storage 尚未提前删除
[ ] Debug full PASS
[ ] Release full PASS
```

---

# 7. C09.1-03 — RuntimeProjectionCutover

## 7.1 目标

在删除 legacy Snapshot 之前，先一次性完成：

```text
RuntimeDb Schema 收敛
v2 ReportPlugins → RuntimeDb logical projection
dcpctl status plugins → logical projection
Worker offline → logical Plugin 行删除
```

因此 C09.1-04 删除 Snapshot 时没有运维投影断档。

---

## 7.2 RuntimeDb 定位

始终保持：

```text
WorkerService memory
    = 业务权威

RuntimeDb
    = best-effort 运维投影

dcpctl
    = RuntimeDb 只读消费者
```

禁止：

```text
RuntimeDb → routing
RuntimeDb → Worker selection
RuntimeDb → restart recovery
RuntimeDb 写失败 → 回滚业务状态
```

---

## 7.3 RuntimeDb Schema v3：一次冻结

当前 RuntimeDb：

```text
PRAGMA user_version = 2
```

C09.1-03 固定改为：

```sql
PRAGMA user_version = 3;
PRAGMA foreign_keys = ON;

CREATE TABLE runtime_meta (
    singleton INTEGER PRIMARY KEY CHECK (singleton = 1),
    owner_pid INTEGER NOT NULL CHECK (owner_pid > 0),
    mode TEXT NOT NULL CHECK (mode IN ('master', 'standalone')),
    ready INTEGER NOT NULL CHECK (ready IN (0, 1))
);

CREATE TABLE worker_runtime (
    worker_endpoint TEXT PRIMARY KEY,

    projection_sequence INTEGER NOT NULL
        CHECK (projection_sequence > 0),

    status TEXT NOT NULL
        CHECK (status IN ('ONLINE', 'OFFLINE'))
);

CREATE TABLE plugin_runtime (
    worker_endpoint TEXT NOT NULL,

    type TEXT NOT NULL
        CHECK (type IN ('model', 'host')),

    subtype TEXT NOT NULL DEFAULT '',

    id INTEGER NOT NULL
        CHECK (id > 0),

    name TEXT NOT NULL
        CHECK (length(name) > 0),

    PRIMARY KEY(worker_endpoint, type, subtype, id),

    FOREIGN KEY(worker_endpoint)
        REFERENCES worker_runtime(worker_endpoint)
        ON DELETE CASCADE
);

CREATE INDEX plugin_runtime_worker
    ON plugin_runtime(worker_endpoint);
```

### 7.3.1 明确删除的 `worker_runtime` 列

删除：

```text
worker_instance_id
active_tasks
max_tasks
```

原因：

```text
dcpctl 当前不消费 capacity/load
RuntimeDb 不是 WorkerState 副本
这些字段不是恢复权威
```

不要为了“信息更全”继续保留。

### 7.3.2 `projection_sequence` 明确保留

`projection_sequence` **保留**，但唯一语义是：

```text
防止 WorkerService 锁外 best-effort SQLite 写发生乱序覆盖
```

典型情况：

```text
旧事件先提交内存
↓
释放 WorkerService 锁
↓
新事件提交内存并先写 RuntimeDb
↓
旧事件晚拿到 RuntimeDb mutex

没有 sequence：
    旧投影会覆盖新投影

有 sequence：
    stale projection 被忽略
```

它不是：

```text
ReportPlugins revision
Worker session generation
跨进程协议字段
dcpctl 展示字段
```

不进入任何 Proto。

继续由：

```text
WorkerService::m_projectionSequence
```

在以下**已通过业务校验的内存状态变更**后递增：

```text
RegisterWorker
ApplyPluginReport
Worker offline/remove
```

---

## 7.4 RuntimeDb C++ 类型/API 收敛

`WorkerRuntimeRow` 收缩为：

```cpp
struct WorkerRuntimeRow
{
    std::string endpoint;
    std::uint64_t sequence = 0;
};
```

`PluginRuntimeRow` 收缩为逻辑字段：

```cpp
struct PluginRuntimeRow
{
    PluginType type = PluginType::kUnspecified;
    std::string subtype;
    std::int64_t id = 0;
    std::string name;
};
```

`PluginRuntimeRow::type` 与 SQLite `TEXT` 的转换只允许复用现有统一映射：

```cpp
PluginTypeName(type)
ParsePluginType(value)
```

数据库边界固定：

```text
PluginType::kModel
    ↔ "model"

PluginType::kHost
    ↔ "host"
```

不得在 `RuntimeDb.cpp` 再定义第二套：

```text
ToString(PluginType)
PluginTypeFromString(...)
type == kModel ? "model" : "host"
```

注意两个边界的输出合同不同：

```text
RuntimeDb TEXT:
    "model" / "host"

HTTP /plugins protobuf JSON:
    "MODEL" / "HOST"
```

不得把 RuntimeDb 内部字符串直接当作 HTTP golden。

不得再包含：

```text
instanceId
processId
rpcEndpoint
activeTasks
maxTasks
```

RuntimeDb API 收敛为语义明确的：

```cpp
bool ProjectWorker(const WorkerRuntimeRow& worker);

bool ProjectPlugins(
    const WorkerRuntimeRow& worker,
    const std::vector<PluginRuntimeRow>& plugins);

bool ProjectOffline(const WorkerRuntimeRow& worker);
```

旧：

```text
ProjectSnapshot
```

本阶段退出 Plugin 投影路径，C09.1-04 随 legacy Snapshot 一并删除。

---

## 7.5 `ProjectPlugins()` 原子替换规则

`ApplyPluginReport()`：

```text
锁内：
    校验 Worker session
    校验 Plugin name invariant
    更新内存 full set
    sequence = ++m_projectionSequence

释放 WorkerService 锁

RuntimeDb::ProjectPlugins(...)
    best-effort
```

RuntimeDb 单事务：

```text
1. 只有 incoming projection_sequence
       > worker_runtime.projection_sequence
   才接受本次投影

2. 将 worker_runtime 标记 ONLINE
   并更新 projection_sequence

3. DELETE FROM plugin_runtime
   WHERE worker_endpoint = ?

4. INSERT 当前完整 Plugin logical set

5. COMMIT
```

如果 sequence stale：

```text
整个事务不改 Worker
不删 Plugin
不插 Plugin
直接成功 no-op
```

---

## 7.6 Worker OFFLINE：显式删 Plugin 行

正常 offline 语义固定：

```sql
BEGIN;

UPDATE worker_runtime
SET status = 'OFFLINE',
    projection_sequence = ?
WHERE worker_endpoint = ?
  AND ? > projection_sequence;

-- 只有上面的新 sequence 被接受时才执行
DELETE FROM plugin_runtime
WHERE worker_endpoint = ?;

COMMIT;
```

实际实现可用 upsert，但语义必须等价。

**不得依赖**：

```text
ON DELETE CASCADE
```

来实现 Worker offline。

原因：

```text
offline Worker 行必须继续保留
dcpctl status workers 需要 OFFLINE 行
```

`ON DELETE CASCADE` 只作为：

```text
worker_runtime 行真的被物理 DELETE 时
数据库完整性兜底
```

测试必须验证：

```text
ProjectOffline()
    worker_runtime 行仍存在且 OFFLINE
    plugin_runtime 对应行全部删除
```

---

## 7.7 `AVAILABLE` 不存储

`plugin_runtime` **没有**：

```text
status
```

`dcpctl status plugins` 的：

```text
AVAILABLE
```

由：

```text
当前 ready RuntimeDb 中存在 logical plugin_runtime 行
```

推导。

Worker offline 正常路径会删掉其 Plugin 行，因此：

```text
row exists
    → AVAILABLE

row absent
    → 不提供该逻辑能力
```

禁止为了 CLI 展示重新增加：

```sql
plugin_runtime.status
```

---

## 7.8 dcpctl 必须在 C09.1-03 同提交切换数据模型

当前：

```text
scripts/deploy/dcpctl
```

读取：

```sql
SELECT
    process_id,
    plugin_id,
    status,
    worker_endpoint,
    rpc_endpoint
FROM plugin_runtime
```

并维护：

```text
RUNTIME_PLUGIN_ID_BY_PID
RUNTIME_PLUGIN_STATUS_BY_PID
RUNTIME_PLUGIN_WORKER_BY_PID
RUNTIME_PLUGIN_ENDPOINT_BY_PID
RUNTIME_PLUGIN_DUPLICATE_PID
```

然后通过本地 Plugin PID 与 RuntimeDb 匹配。

该模型在 logical projection 后必须整体删除。

### 7.8.1 Python sqlite3 暂时保留，但 SQL 必须改

C09.1-03 仍可继续使用 Python sqlite3 读取 RuntimeDb，
R11 才切 packaged `sqlite3` CLI。

但查询必须改为：

```sql
SELECT
    type,
    subtype,
    id,
    name,
    worker_endpoint
FROM plugin_runtime
ORDER BY type, subtype, id, worker_endpoint;
```

Worker：

```sql
SELECT worker_endpoint, status
FROM worker_runtime;
```

### 7.8.2 Shell 内存模型改为 logical Plugin

删除所有：

```text
RUNTIME_PLUGIN_*_BY_PID
RUNTIME_PLUGIN_DUPLICATE_PID
```

`collect_plugin_status()` 不再：

```text
读 pid file
resolve dcp_model_host / dcp_plugin_host
用 process_id 去 RuntimeDb 关联
用 rpc_endpoint 判断状态
```

改为直接消费：

```text
type
subtype
id
name
worker_endpoint
```

logical rows。

`list_plugin_instances()`：

```text
仍可服务 start/stop 等安装配置场景
但不得再作为 status plugins 的权威数据源
```

`dcpctl status plugins` 语义：

```text
TYPE
SUBTYPE
ID
NAME
STATUS=AVAILABLE
WORKER
```

不展示/依赖：

```text
Plugin PID
Plugin rpc_endpoint
Plugin instance_id
```

`--format=json` 同样使用 logical 字段。

---

## 7.9 RuntimeDb 每次启动重建，不做历史迁移

当前 `RuntimeDb::Initialize()` 会：

```text
删除旧 plugin_runtime.db / wal / shm
重新 CreateSchema
```

因此：

```text
RuntimeDb schema v2 → v3
```

不需要 migration SQL。

它与：

```text
plugin.db Schema v5
```

是完全不同的数据库/版本体系，不得混淆。

R11 不再做第二次 RuntimeDb 业务 Schema 迁移。

---

## 7.10 legacy Snapshot 在本阶段的限制

C09.1-03 仍允许旧 Snapshot 代码存在一个提交窗口，
但必须满足：

```text
Plugin logical projection
    = 只来自 v2 ReportPlugins
```

旧 `ProjectSnapshot()`：

```text
不得再写 plugin_runtime
```

如果仍临时写 `worker_runtime`：

```text
也不得覆盖更高 projection_sequence 的 v2 投影
```

C09.1-04 随 Snapshot 一起整体删除。

---

## 7.11 测试

RuntimeDb：

```text
PRAGMA user_version == 3

worker_runtime columns 精确为：
    worker_endpoint
    projection_sequence
    status

plugin_runtime columns 精确为：
    worker_endpoint
    type
    subtype
    id
    name

v2 ReportPlugins → full-set replace
旧 sequence 晚到 → no-op
新 sequence → replace

ProjectOffline：
    Worker 行保留 OFFLINE
    Plugin 行显式删除

plugin_runtime 无 status/PID/rpc_endpoint/session 字段
PluginType TEXT round-trip 统一通过 PluginTypeName()/ParsePluginType()
```

dcpctl：

```text
status plugins 不读取 process_id
不按 PID 匹配
不读取 rpc_endpoint
AVAILABLE 由 logical row 存在推导
Worker offline 后 Plugin 不再展示 AVAILABLE
JSON/table 均使用 logical fields
```

投影错误：

```text
RuntimeDb 写失败：
    WARN
    不影响 ReportPlugins 业务成功
```

---

## 7.12 退出条件

```text
[ ] RuntimeDb user_version=3
[ ] worker_runtime 最终列已冻结
[ ] projection_sequence 只作内部投影 fencing
[ ] active_tasks/max_tasks/worker_instance_id 已删除
[ ] plugin_runtime 为 logical schema
[ ] Worker offline 显式删除 Plugin 行
[ ] AVAILABLE 由行存在推导
[ ] dcpctl 已从 PID-instance 模型切到 logical Plugin 模型
[ ] Python sqlite3 仅作为 R11 前临时读取实现
[ ] legacy Snapshot 不再负责 Plugin projection
[ ] Debug full PASS
[ ] Release full PASS
```

---

# 8. C09.1-04 — WorkerMasterV2Only

## 8.1 目标

C09.1-04 同提交完成：

```text
Worker→Master legacy Snapshot 删除
Plugin v1 metadata feeder 删除
EnrichLegacyMetadata/legacy merge 删除
Worker legacy metadata storage 删除
Worker registration ticket
Worker heartbeat Snapshot 语义彻底改为 Heartbeat
```

因为 C09.1-03 已提前切好 RuntimeDb/dcpctl logical projection，
本提交不会造成运维状态断档。

---

## 8.2 Worker registration ticket

唯一承载：

```text
src/master/Worker/MasterControlV2Rpc.h/.cpp
```

成员：

```cpp
using RegistrationTicket = std::uint64_t;

bthread::Mutex m_registrationMutex;
RegistrationTicket m_registrationSeq = 0;
std::unordered_map<std::string, RegistrationTicket> m_latestTicket;
```

流程：

```text
锁内拿 ticket
锁外 Probe
锁内校验 latestTicket + commit
```

删除：

```text
持 registration mutex 跨 Probe
```

ticket 不进：

```text
Proto
WorkerSlot
RuntimeDb
```

---

## 8.3 删除 legacy Snapshot

Worker 删除：

```text
m_legacyStub
CallLegacySnapshot
CaptureLegacySnapshot
m_lastSnapshotFingerprint
legacy revision/snapshot generation
```

Master 删除：

```text
ApplySnapshot
GetAcceptedSnapshotRevision
WorkerReportRpc legacy snapshot path
legacy snapshot state
```

最终：

```proto
message ReportPluginsRequest
{
    string endpoint = 1;
    string session_id = 2;
    repeated dcp.common.v2.Plugin plugins = 3;
}
```

是唯一 Plugin 控制面集合。

---

## 8.4 同提交删除 legacy Plugin metadata 链

现在 `CaptureLegacySnapshot()` 已删除，可以安全同步删除：

```text
PluginRegistrationRpc
PluginService::EnrichLegacyMetadata
PluginDirectory::EnrichLegacyMetadata
MergeLegacyMetadataLocked / MergeCommandLocked legacy 分支
只服务 legacy descriptor 的 HasDescriptorConflict 分支
legacy PluginRegistryService
legacy plugin_registration.proto
RegistrationSession legacy stub/feeder
```

删除无真实 consumer 字段：

```text
PluginDescriptor.contractDigest
PluginDescriptor.modelInfoJson
PluginDescriptor.capabilities

RegisterPluginCommand.processId
RegisterPluginCommand.protocolVersion

PluginInstance.processId
PluginInstance.protocolVersion
```

如果 `PluginDescriptor` 最终只包：

```text
PluginInfo identity
```

则整个删除，直接使用真实 C++ identity 类型。

如果：

```text
src/common/Protocol/Common/plugin_descriptor.proto
src/common/Protocol/PluginDescriptorValidation.*
```

无正式 consumer：

```text
同提交删除
```

Plugin 进程内部仍有真实用途的：

```text
PluginProcessConfig.protocolVersion
```

不得机械删除。

---

## 8.5 Worker heartbeat interval：5s → 5s，语义改名

当前：

```text
MasterSessionOptions::snapshotInterval{5000}
worker.master_session.snapshot_interval_ms
```

最终：

```text
MasterSessionOptions::heartbeatInterval{5000}
worker.master_session.heartbeat_interval_ms
```

实际发送周期不变：

```text
5s → 5s
```

但 Snapshot 语义彻底退出。

精确修改至少：

```text
src/worker/Master/MasterSession.h
src/worker/Master/MasterSession.cpp
src/worker/App/WorkerConfig.cpp

test/worker/unit/MasterSessionTest.cpp
test/worker/unit/WorkerConfigTest.cpp
test/worker/unit/WorkerAppLifecycleTest.cpp
```

`WorkerAppLifecycleTest.cpp` 当前也构造：

```text
masterSession.snapshotInterval
```

必须同步改名，不能只依赖最终 grep 兜底。

所有：

```text
heartbeat loop
re-register loop
ReportPlugins retry/backoff base
maxBackoff
```

如果当前引用 `snapshotInterval`，统一改为 `heartbeatInterval`。

---

## 8.6 Master Worker timeout：45s → 15s

当前真实配置适配器：

```text
src/master/App/MasterConfig.cpp
```

不是其它 `Config/` 目录。

删除：

```cpp
WorkerServiceOptions::snapshotTtl{45000};
WorkerServiceOptions::firstSnapshotGracePeriod{45000};
```

新增：

```cpp
std::chrono::milliseconds heartbeatTimeout{15000};
```

YAML：

```text
删除：
master.worker_directory.snapshot_ttl_ms
master.worker_directory.first_snapshot_grace_period_ms

新增：
master.worker_directory.heartbeat_timeout_ms
```

`src/master/App/MasterConfig.cpp` 必须同步改三处：

```text
1. reader.Fill(...)
2. 临时 duration 变量
3. 合法性校验
```

删除当前：

```cpp
snapshotTtlMs <= 0 ||
firstSnapshotGracePeriodMs <= 0
```

改为：

```cpp
heartbeatTimeoutMs <= 0
```

并最终赋值：

```cpp
appOptions.masterConfig.workerService.heartbeatTimeout =
    std::chrono::milliseconds(heartbeatTimeoutMs);
```

`IsExpired()`：

```cpp
return HasElapsed(
    state.lastHeartbeatAt,
    m_options.heartbeatTimeout,
    now);
```

`IsFresh()` / sweep：

```text
只使用 lastHeartbeatAt + heartbeatTimeout
```

删除：

```text
hasAcceptedSnapshot
lastSnapshotAt
firstSnapshotGracePeriod
```

---

## 8.7 Worker session fencing

Master 只接受：

```text
current endpoint/instance_id
```

旧：

```text
Heartbeat
ReportPlugins
```

全部拒绝。

Worker restart：

```text
new instance_id
→ RegisterWorker
→ full ReportPlugins
```

Master restart：

```text
Heartbeat registered=false
→ re-register
→ full ReportPlugins
```

---

## 8.8 测试

注册：

```text
S2 Worker Probe 慢
S3 新 session 先提交
S2 stale/no-op
```

Snapshot 删除：

```text
无 CaptureLegacySnapshot
无 WorkerReportRpc legacy path
无 PluginRegistrationRpc
无 EnrichLegacyMetadata
无 legacy metadata merge
```

Heartbeat：

```text
heartbeatInterval 默认 5000ms
heartbeatTimeout 默认 15000ms

超过 timeout 淘汰
未超过不误删

IsFresh/IsExpired 只看 lastHeartbeatAt
```

Config：

```text
MasterConfigTest：
    新 heartbeat_timeout_ms 正常解析
    0/负数拒绝
    legacy snapshot_ttl_ms 不再作为正式配置

WorkerConfigTest：
    heartbeat_interval_ms 正常解析

WorkerAppLifecycleTest：
    无 snapshotInterval 构造残留
```

---

## 8.9 退出条件

```text
[ ] Worker ticket 完成
[ ] legacy Snapshot 全删
[ ] v1 metadata feeder 全删
[ ] legacy metadata storage 无死字段
[ ] Worker heartbeatInterval 默认 5s
[ ] Master heartbeatTimeout 默认 15s
[ ] MasterConfig 真实路径/校验已同步
[ ] WorkerAppLifecycleTest 已改
[ ] RuntimeDb/dcpctl 因 C09.1-03 无断档
[ ] Debug full PASS
[ ] Release full PASS
```

---

# 9. C09.1-05 — CalculateAndLifecycleCleanup

## 9.1 删除 message 驱动机器分支

删除：

```text
WorkerClient.cpp
response.message() == "worker capacity exceeded"
```

最终：

```text
Master route/capacity
    → WorkerService::Reserve

RPC Controller Failed
    → transport failure

Controller OK + success=false
    → calculation failed

message
    → 只记录/返回诊断
```

不引入 `CalculateCode`。

---

## 9.2 ReserveResult

固定：

```cpp
enum class ReserveFailure
{
    NotFound,
    Unavailable
};

using ReserveResult =
    std::variant<WorkerReservation, ReserveFailure>;
```

选择 + active++ 必须同一临界区完成。

`WorkerReservation` 持有捕获的：

```text
shared_ptr<WorkerSlot>
```

析构只释放该旧 slot。

---

## 9.3 最终 Heartbeat 合同

```text
Worker → Master
    interval = 5s
    timeout  = 15s

Plugin → Worker
    interval = 5s
    timeout  = 15s
```

原则：

```text
timeout >= 3 * interval
```

---

## 9.4 Worker→Master

C09.1-04 已完成：

```text
snapshotInterval{5000}
→ heartbeatInterval{5000}

snapshotTtl{45000}
→ heartbeatTimeout{15000}
```

C09.1-05 只做最终时序回归。

---

## 9.5 Plugin→Worker heartbeat：10s → 5s

当前：

```text
src/plugins/Core/PluginProcessConfig.h
src/plugins/Core/RegistrationSession.h
config/dcp.yaml

plugin.heartbeat_interval_ms = 10000
```

最终：

```text
5000
```

同步：

```text
src/plugins/Core/PluginProcessConfig.*
src/plugins/Core/RegistrationSession.*
config/dcp.yaml

test/plugins/unit/PluginProcessConfigTest.cpp
test/plugins/integration/RegistrationSessionTest.cpp
test/plugins/integration/ModelHostWorkerRegistrationTest.cpp
```

测试可以使用更短测试值，但生产默认固定 5s。

---

## 9.6 Worker Plugin timeout：30s → 15s

当前：

```text
src/plugins/PluginConstants.h
    kDefaultPluginHeartbeatTimeoutMs = 30000

src/worker/Plugin/PluginDirectory.h
    heartbeatTimeout{30000}

src/worker/App/WorkerApp.h
    pluginHeartbeatTimeoutMs = kDefaultPluginHeartbeatTimeoutMs
```

最终：

```text
kDefaultPluginHeartbeatTimeoutMs = 15000
PluginDirectoryOptions::heartbeatTimeout{15000}
```

同步：

```text
src/plugins/PluginConstants.h

src/worker/Plugin/PluginDirectory.*
src/worker/App/WorkerApp.*
src/worker/App/WorkerConfig.cpp

test/worker/unit/PluginDirectoryTest.cpp
test/worker/unit/PluginServiceTest.cpp
test/worker/unit/WorkerConfigTest.cpp
```

---

## 9.7 Standalone 必须同步核对 30s → 15s

Standalone 默认值当前通过：

```cpp
kDefaultPluginHeartbeatTimeoutMs
```

传导，因此常量改为 15s 后默认会自动变化。

但仍必须显式核对：

```text
src/standalone/App/StandaloneApp.h
src/standalone/App/StandaloneConfig.cpp

standalone.plugin_heartbeat_timeout_ms
```

以及：

```text
test/standalone/unit/StandaloneConfigTest.cpp
test/scripts/test_standalone_e2e.sh
```

如果测试/示例配置断言 30000：

```text
同步改为 15000
```

如果 E2E 显式覆盖 timeout：

```text
可以保留短测试值
但要满足 timeout >= 3 * interval
```

不得因为默认通过公共常量传导就跳过 Standalone 回归。

---

## 9.8 生命周期测试时序

逐项核对：

```text
Plugin heartbeat retry
Plugin timeout eviction
Plugin re-register
stale Plugin heartbeat
stale Calculate failure

Worker heartbeat timeout
Worker re-register
Master restart recovery
Worker restart recovery

Standalone plugin lifecycle

E2E:
    sleep
    wait_until
    deadline
```

优先：

```text
fake/injected clock
```

必须真实等待时：

```text
测试使用更短配置
```

生产默认仍：

```text
5s / 15s
```

---

## 9.9 代码规范收口

处理：

```text
RegistrationSession.cpp 同目录 include 去前缀
Worker public API 必要中文 Doxygen
错误信息中文
kDefaultWorkerMaxConcurrency 复用
reset(new brpc::Server()) → make_unique
失实 Snapshot/discovery 注释删除
```

---

## 9.10 测试

```text
无 message 文本判等机器控制流
Reserve NotFound / Unavailable 正确
并发 active 不超过 capacity
旧 reservation 只释放旧 slot

Worker→Master 5s/15s
Plugin→Worker 5s/15s
Standalone 默认 Plugin timeout=15s

所有 timeout/re-register/E2E 时序已同步
```

---

# 10. C09.1-06 — OfflineDependencyClosure

## 10.1 当前问题

`conanfile.py` 已要求：

```text
cpp-httplib/0.47.0
nlohmann_json/3.12.0
```

但受控：

```text
.offline-env/cache/recipes
.offline-env/cache/sources
```

没有 cpp-httplib 完整离线闭包。

同时当前：

```text
.offline-env/verify.sh
```

硬编码：

```bash
if [[ ${#SOURCE_ARCHIVES[@]} -ne 14 ]]; then
    ...
fi
```

因此即使正确加入 cpp-httplib：

```text
verify.sh 也会因为 source 数量从 14 变化而失败
```

---

## 10.2 cpp-httplib 纳入受控 bundle

纳入：

```text
recipe
source archive
checksum
必要 recipe metadata
```

不得依赖：

```text
~/.conan2
.offline-env/conan-home 历史缓存
remote
```

---

## 10.3 bootstrap

必须从受控 bundle 重建 fresh conan-home：

```text
cpp-httplib
nlohmann_json
以及 conanfile.py 全部 requires
```

并支持：

```text
conan install --no-remote
```

---

## 10.4 `verify.sh` 删除 source 数量硬编码

必须直接删除：

```bash
${#SOURCE_ARCHIVES[@]} -ne 14
```

这类固定数量合同。

**禁止**：

```text
14 → 15
```

因为下次依赖变化还会重复失败。

新的静态入口依赖清单来自根：

```text
conanfile.py
```

当前必须至少覆盖：

```text
requires
test_requires
```

其中：

```text
requires
    = 正式 host 依赖

test_requires
    = 测试依赖
```

当前根 `conanfile.py` 没有根级 `build_requires`，因此文档不得把：

```text
requires + build_requires
```

写成当前代码事实。

静态入口检查：

```text
解析 root requires + test_requires
↓
逐个确认 direct dependency：
    recipe 存在
    source bundle 存在
    checksum 被 SHA256SUMS 覆盖
```

但解析根 `conanfile.py` 本身不能证明完整闭包，因为还存在：

```text
transitive dependencies
recipe 的 tool/build context dependencies
完整 host/build/test dependency graph
```

因此最终闭包权威验收必须是：

```text
fresh conan-home
↓
bootstrap 受控 bundle
↓
conan install --no-remote
```

由 Conan 自己解析完整：

```text
host graph
build graph
test dependency graph
transitive dependency graph
```

结论：

```text
root requires + test_requires
    = 静态入口覆盖

fresh --no-remote Conan graph
    = 完整离线闭包验收
```

可以继续保留：

```text
source archive 不含 binary package
不含 credentials/auth/remotes
512 MiB 分发上限
SHA256SUMS
```

这些静态安全检查。

---

## 10.5 测试

至少增加：

```text
verify.sh 不包含固定 source archive 数量判断

缺任一 conanfile.py requires/test_requires direct dependency：
    verify FAIL

遗漏 test_requires（例如 gtest）：
    verify FAIL

加入额外合法 require/test_require：
    不因“数量变化”本身失败
    只按闭包是否完整判断
```

---

## 10.6 R09.1 clean gate

从：

```text
clean source tree
fresh conan-home
no remote
```

执行：

```text
bootstrap
Debug build
Debug full tests
Release build
Release full tests
```

开发机历史 cache 不能参与验收。

---

# 11. R09.1 Definition of Done

只有以下全部满足，才能进入 R10。

## 协议/控制面

```text
[ ] 7 处 v2 runtime fencing 字段均保持 instance_id，C++ 对应 instanceId
[ ] Plugin/Worker registration ticket 测试通过
[ ] v1 Plugin Register 删除
[ ] legacy Worker Snapshot 删除
[ ] v2 ReportPlugins 为唯一 Plugin 集合权威
[ ] legacy feeder 已彻底删除
```

## HTTP/discovery

```text
[ ] GET /api/dcp/v1/plugins 可用
[ ] master_http.proto common_v2 import/CMake/build-order 正确
[ ] /plugins JSON golden 固定：id 为字符串，type 为 MODEL/HOST 枚举名，空 subtype 省略
[ ] /algorithms 删除
[ ] /models 删除
[ ] capabilities/model_info_json 不再跨 Worker→Master
[ ] name conflict 现有 invariant regression test PASS
```

## Lifecycle

```text
[ ] message 不参与机器分支
[ ] Worker→Master 默认 5s/15s
[ ] Plugin→Worker 默认 5s/15s
[ ] Standalone Plugin timeout 默认 15s
[ ] stale heartbeat/report/failure 不影响新 session
```

## RuntimeDb/dcpctl

```text
[ ] RuntimeDb user_version=3
[ ] worker_runtime 最终 Schema 已冻结
[ ] projection_sequence 只作内部 stale-write fencing
[ ] worker_instance_id/active_tasks/max_tasks 删除
[ ] plugin_runtime 为 logical Plugin schema
[ ] Plugin row 无 status/PID/rpc_endpoint/session
[ ] Worker OFFLINE 显式删除其 Plugin rows
[ ] dcpctl status plugins 不再按 PID 匹配
[ ] AVAILABLE 由 logical row 存在推导
[ ] Snapshot 删除前已完成 v2 projection cutover
```

## 构建

```text
[ ] cpp-httplib recipe/source/checksum 已进入受控 bundle
[ ] verify.sh 无固定 source 数量
[ ] 静态 direct dependency 从 conanfile.py requires + test_requires 推导
[ ] fresh --no-remote Conan graph 验证完整 host/build/test/transitive 闭包
[ ] fresh conan-home --no-remote PASS
[ ] clean Debug build/tests PASS
[ ] clean Release build/tests PASS
```

---

# 12. R10 — cpp-httplib 北向 HTTP 切换

R10 只替换北向 HTTP 技术实现，不重新设计业务合同。

---

## 12.1 技术边界

```text
External HTTP
    = cpp-httplib + nlohmann/json

Internal RPC
    = brpc + protobuf
```

`httplib::*` 只允许：

```text
src/master/Http/
```

不得渗透：

```text
JobService
WorkerService
JobRegistry
common
worker
plugins
```

---

## 12.2 HttpServer

```text
master/Http/HttpServer.h
master/Http/HttpServer.cpp
```

生命周期：

```text
Start
Stop
Join
```

禁止 Stop 后重新构造一个空 Server 来“恢复可启动状态”。

---

## 12.3 HttpGateway

只负责：

```text
HTTP method/path
raw body
JSON parse/serialize
legacy adapter
JobService 调用
HTTP response
```

不拥有：

```text
Job state
Worker state
Plugin state
```

---

## 12.4 最终 HTTP 入口：精确清单

### Plugin 查询

```http
GET /api/dcp/v1/plugins
```

### route-key 同步执行

```http
POST /api/dcp/v1/plugins/{type}/{subtype}/{id}/calculate
POST /api/dcp/v1/plugins/{type}/{id}/calculate
```

### route-key 异步执行

```http
POST /api/dcp/v1/plugins/{type}/{subtype}/{id}/jobs
POST /api/dcp/v1/plugins/{type}/{id}/jobs
```

### Job 查询

```http
GET /api/dcp/v1/jobs/{job_id}
```

### 明确保留的现有 legacy HTTP

R10 必须继续保留当前 characterization 已覆盖的：

```http
POST /api/dcp/v1/jobs/calculate
GET  /api/dcp/v1/jobs/status?job_id={job_id}
```

以及当前：

```text
/api/dcp/v1/jobs/* => QueryJob
```

所代表的既有 Job 查询兼容行为。

不得因为切换到 cpp-httplib 静默删除上述入口。

旧同步请求：

```json
{
  "id": 123,
  "input_payload": {}
}
```

只在 HttpGateway 转成内部：

```text
routeKey
data
```

---

## 12.5 legacy id 歧义

```text
0 个 PluginKey 匹配 id
    → NotFound

1 个
    → 执行

>1 个
    → Conflict
    → 要求 route-key URL
```

禁止静默选择。

---

## 12.6 HTTP 兼容原则

以 R00/R09.1 characterization 为准：

```text
现有 status code
JSON envelope
job_id
Content-Type
错误结构
/plugins Plugin JSON golden
```

其中 `/plugins` 必须继续保持：

```json
{
  "id": "123",
  "type": "MODEL",
  "name": "bellhop"
}
```

本轮不擅自：

```text
200 → 202
新增 415
改字段名
改 success/error JSON 形态
```

如以后规范化 REST，独立 API version 处理。

---

## 12.7 删除 brpc HTTP 壳

cpp-httplib 全量/E2E PASS 后删除：

```text
master_http.proto
dcp_master_http_protocol
brpc HTTP Service
HTTP protobuf DTO
```

`/plugins` JSON 合同保持不变。

---

## 12.8 R10 测试

必须覆盖：

```text
GET /plugins

route-key sync
route-key async
GET /jobs/{job_id}

POST /jobs/calculate            ← legacy 保留
GET  /jobs/status?job_id=...    ← legacy 保留
现有 /jobs/* 查询兼容

legacy id/input_payload
duplicate id conflict

invalid JSON
empty body
path validation
Master→Worker transport failure
queue full
success data JSON
invalid success data
Stop/Start lifecycle
```

所有 characterization/golden tests 必须继续通过。

---

# 13. R11 — RuntimeDb / dcpctl 运维实现收尾

R09.1 已经完成：

```text
RuntimeDb logical projection
```

所以 R11 不再做第二次业务 Schema 迁移。

R11 只收尾运维实现。

---

## 13.1 删除 Python sqlite3 依赖

当前：

```text
dcpctl = Bash
+ 内嵌 Python sqlite3
```

改为：

```text
dcpctl
↓
<PREFIX>/tools/sqlite3
↓
-readonly plugin_runtime.db
```

删除 Python sqlite3 status path。

---

## 13.2 packaged sqlite3

发布包必须包含受控 sqlite3 CLI：

```text
<PREFIX>/tools/sqlite3
```

`dcpctl` 不使用系统随机版本：

```text
/usr/bin/sqlite3
```

除非明确设计为 fallback；本方案默认不需要 fallback。

---

## 13.3 dcpctl 最终语义

`status plugins`：

```text
TYPE
SUBTYPE
ID
NAME
WORKER
STATUS
```

`AVAILABLE`：

```text
Master 当前逻辑 Plugin 集合包含该 Plugin
```

不是：

```text
OS PID verified
Plugin endpoint verified
```

---

## 13.4 R11 测试

```text
packaged sqlite3 存在
read-only query
无 Python sqlite3 dependency
dcpctl table output
dcpctl json output
RuntimeDb unavailable
stale RuntimeDb owner PID
Worker offline
Plugin logical projection
install/package 包含 sqlite3 CLI
```


## 13.5 `stale RuntimeDb owner PID` 的唯一语义

R09.1 完成后：

```text
plugin_runtime
```

已经没有：

```text
process_id
Plugin PID
rpc_endpoint
```

`dcpctl status plugins` 也不再按 Plugin PID 与 RuntimeDb 做匹配。

因此 R11 中：

```text
stale RuntimeDb owner PID
```

只允许指：

```text
runtime_meta.owner_pid
```

也就是：

```text
当前 plugin_runtime.db 属于哪个 Master / Standalone 进程
```

典型：

```text
当前 Master PID = 123
runtime_meta.owner_pid = 456

→ RuntimeDb 不属于当前 Master
→ 投影不能直接信任
→ dcpctl 按既定规则显示 UNKNOWN / not-ready
```

不得重新引入：

```text
Plugin PID stale 检查
Plugin PID → plugin_runtime 匹配
Plugin process_id 字段
```

因为这些都与 logical Plugin projection 相冲突。


---

# 14. R12 — Feature Enable / Release

R01 起 Schema 已支持：

```text
(type, subtype, id)
```

但迁移阶段一直保持：

```text
subtype = ""
id 全局唯一
```

R12 才正式启用：

```text
subtype != ""
不同 PluginKey 允许相同 id
```

---

## 14.1 subtype

非空：

```text
[a-z0-9][a-z0-9_-]{0,63}
```

空：

```text
表示无 subtype
```

---

## 14.2 route key

统一：

```text
有 subtype:
    type/subtype/id

无 subtype:
    type/id
```

只有：

```cpp
MakeRouteKey(const PluginKey&)
```

可以生成。

---

## 14.3 部署复合身份

贯穿：

```text
plugin.db
Resolver
package manifest
install
upgrade
uninstall
config path
systemd unit/pidfile（如果存在）
dcpctl
```

推荐目录：

```text
plugins/{type}/{subtype}/{id}/
plugins/{type}/{id}/
```

禁止任何脚本继续假定：

```text
id 全局唯一
```

---

## 14.4 故障 E2E

旧 HA E2E 不必原样恢复。

但新架构仍需要：

```text
Master restart
Worker restart
Plugin restart
Worker timeout
Plugin timeout
same endpoint new session
stale Plugin heartbeat
stale Plugin failure
stale Worker ReportPlugins
multi Worker route
capacity exhaustion
same id different subtype
same id different type
```

---

## 14.5 安装/升级/回滚

必须验证：

```text
plugin.db v4 → v5
v5 clean install
upgrade
rollback via DB backup
uninstall
package
standalone
distributed
```

旧 binary 不要求直接读 v5。

回滚：

```text
binary rollback
+
restore pre-upgrade v4 DB backup
```

---

# 15. 最终删除清单

R12 完成后生产代码不得存在：

```text
OperationStatus / OperationCode 旧通用错误体系
PluginDescriptor 旧 discovery 类型（若仅剩 identity 则整体删除）
EnrichLegacyMetadata
MergeCommandLocked / legacy descriptor conflict merge
capabilities
model_info_json
modelInfoJson
ModelDescriptor
AlgorithmAvailability
ListAlgorithms
ListModels
/api/dcp/v1/algorithms
/api/dcp/v1/models

Worker StartTask/GetTask
TaskState
Task store
ReportJobEvent

Plugin StartExecution/GetExecution
ExecutionState
Execution store
Lease
HealthCheck
Handshake

legacy Worker Snapshot
revision
accepted_revision
master_epoch

Plugin process_id 上报
Plugin endpoint 上报 Master
Plugin instance_id runtime 命名

master_http.proto
brpc HTTP protobuf shell

Python sqlite3 dcpctl query
```

---

# 16. 最终明确保留

```text
Plugin
    type/subtype/id/name

Plugin instance_id
    Worker-local runtime fencing

Worker instance_id
    Master-side session fencing

WorkerReservation
    原子 capacity 预留

ReserveFailure
    NotFound / Unavailable

Calculate
    success + data + message

JobState
    Master C++ only

RuntimeDb
    logical ops projection only

/plugins
    唯一 Plugin 查询入口
```

---

# 17. 最终不增加

```text
CalculateCode
RegisterPluginDisposition
PluginInfo
ReportedPlugin
ModelMetadata
Lease generation
master_epoch
Plugin PID 上报
Plugin endpoint 上报 Master
Job persistence
多 Master HA
自动 Worker retry
```

---

# 18. 推荐提交顺序

严格按：

```text
C09.1-01  refactor(http): 固化 /plugins 并删除 algorithms/models discovery consumer
C09.1-02  refactor(plugin): 将 v2 注册切为权威并加入 session/ticket fencing
C09.1-03  refactor(runtime): 冻结 RuntimeDb v3 并将 dcpctl 切到 logical Plugin 投影
C09.1-04  refactor(control): 删除 legacy Snapshot/metadata 链并切换 Worker heartbeat 语义
C09.1-05  refactor(exec): 收口 Reserve、message 与 Worker/Plugin/Standalone 生命周期行为
C09.1-06  build(offline): 补齐 cpp-httplib 并移除离线 source 数量硬编码

R10        refactor(http): cpp-httplib 接管北向 HTTP
R11        refactor(ops): dcpctl 切换 packaged sqlite3
R12        feat(plugin): 启用 subtype 与复合身份发布
```

禁止把多个阶段压成一个巨大提交。

每个提交必须做到：

```text
当前 commit 自己就是可工作的系统
```

不能依赖：

```text
“下一个 commit 会修”
```

---

# 19. 当前阶段执行优先级

严格按：

```text
1. C09.1-01
   /plugins 精确 RPC
   master_http.proto → common_v2 CMake/protoc/link/build-order 全闭环
   删除 Master algorithms/models discovery
   Worker legacy metadata 不动

2. C09.1-02
   Plugin v2 Register 成为权威
   instance_id + Plugin ticket
   legacy feeder 收窄为只写 legacy metadata
   禁止 feeder 修改 identity/session/heartbeat/ticket

3. C09.1-03
   RuntimeDb user_version=3
   worker_runtime 最终列冻结
   plugin_runtime logical schema
   projection_sequence 保留为内部 stale-write fencing
   Worker offline 显式删 Plugin rows
   dcpctl 从 PID-instance 模型切 logical Plugin 模型
   Snapshot 暂留但已失去 Plugin projection 权威

4. C09.1-04
   Worker ticket
   删除 Snapshot
   删除 v1 feeder / EnrichLegacyMetadata / legacy storage
   snapshotInterval → heartbeatInterval
   snapshotTtl/firstSnapshotGracePeriod → heartbeatTimeout
   MasterConfig/WorkerAppLifecycleTest 同步

5. C09.1-05
   删除 message 字符串机器协议
   ReserveResult 收口
   Plugin heartbeat 10s→5s
   Plugin timeout 30s→15s
   Standalone timeout 回归
   全生命周期测试时序收口

6. C09.1-06
   cpp-httplib 离线 bundle
   verify.sh 删除 14 个 source cache 硬编码
   conanfile.py requires + test_requires 静态校验
   fresh --no-remote Conan graph 完整闭包验证
   clean Debug/Release
```

全部 PASS 后才进入 R10。

---

# 20. 最终 Definition of Done

## R09.1

```text
无 v1 Plugin 注册运行依赖
无 EnrichLegacyMetadata / legacy metadata merge 死链
无 legacy Snapshot 运行依赖

/plugins 唯一 discovery HTTP
ListPlugins + common_v2 CMake/protoc/link 依赖完整
name conflict 已有 invariant regression test 通过
无 algorithms/models metadata 链

Plugin/Worker registration ticket 并发测试通过
7 处 v2 runtime fencing 字段保持 instance_id，C++ 使用 instanceId
legacy feeder 已证明不能修改 identity/session/liveness/ticket

MasterSession 无 snapshotInterval / snapshot_interval_ms
WorkerService 无 snapshotTtl / firstSnapshotGracePeriod
Worker→Master 默认 5s/15s
Plugin→Worker 默认 5s/15s
Standalone Plugin timeout 默认 15s

RuntimeDb user_version=3
worker_runtime 无 worker_instance_id/active_tasks/max_tasks
projection_sequence 仅内部投影 fencing
plugin_runtime 只有 logical Plugin 字段
Worker OFFLINE 显式删除 Plugin rows
dcpctl 不再按 Plugin PID/rpc_endpoint 匹配
AVAILABLE 由 logical row 存在推导
Snapshot 删除前 RuntimeDb/dcpctl 已切换，无阶段断档

无 message 文本机器协议
所有 heartbeat timeout/re-register E2E 时序已同步

verify.sh 无固定 source 数量
offline static deps 从 conanfile.py requires + test_requires 推导
完整依赖闭包由 fresh Conan home + --no-remote graph 验证
clean offline Debug/Release 全绿
```

## R10

```text
cpp-httplib 正式接管 HTTP
httplib 不渗透 core
旧 HTTP 外部合同保持
master_http.proto 删除
brpc HTTP 壳删除
```

## R11

```text
dcpctl 使用 bundled sqlite3
无 Python sqlite3 依赖
RuntimeDb 仍只做 ops projection
```

## R12

```text
subtype 正式启用
复合 PluginKey 全链通过
same id different PluginKey E2E 通过
upgrade/rollback/package/install/uninstall 全绿
Standalone/Distributed 全绿
Debug/Release 全绿
```

---

# 21. 最终架构摘要

```text
Plugin identity
    = type/subtype/id

Plugin runtime
    = endpoint + instance_id

Worker runtime
    = endpoint + instance_id

Plugin query
    = GET /api/dcp/v1/plugins

/algorithms
/models
    = deleted

HTTP
    = cpp-httplib + nlohmann/json

RPC
    = brpc + protobuf

Calculate
    = success + data + message

Job
    = Master only

sync / async
    = same JobService::Run

async
    = bounded JobExecutor

Worker capacity
    = atomic Reserve
    + WorkerReservation

RuntimeDb
    = logical ops projection only

Heartbeat default
    = 5s / 15s

dcpctl
    = Bash + packaged sqlite3
```

> **本方案的核心不是继续“补兼容层”，而是把已经完成的新执行链真正变成唯一权威，然后再切换 HTTP 与运维实现。**
