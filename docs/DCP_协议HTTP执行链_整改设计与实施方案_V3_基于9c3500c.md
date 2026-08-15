# DCP 协议、HTTP 与执行链整改设计及实施方案 V3

> **方案性质**：C01～C09 之后的新一轮架构整改实施合同
> **代码基线**：`remediation-v1.2`
> **基线 HEAD**：`9c3500c4464a41ddf87f8a6086f9342b8375b1cd`
> **版本**：V3
> **V3 目的**：在 V2 总体架构不变的前提下，复用基线已有同步执行能力，用新 Proto、可验证注册、
> instance fencing、明确 HTTP 合同和分阶段切换解决实施阻塞。
> **处理原则**：此前围绕旧 `Response / JobResult / StructJson / HTTP Result` 路线生成的过渡 patch 全部作废，
> 不继续叠加。
> **运行时兼容**：Master / Worker / Plugin 不支持新旧协议混跑，整体升级。
> **源码迁移兼容**：允许新旧 RPC/Proto target 在迁移阶段短暂共存，以保证每一个实施阶段均可编译、可测试、
> 可回滚。
> **HTTP 兼容**：除已授权删除 `/algorithms`、`/models` 并新增 `/plugins` 外，其余可观测行为按 R00
> characterization 保持。

---

# 1. V3 最终结论

V3 继续采用以下目标架构：

```text
External HTTP
    ↓
cpp-httplib
    ↓
HttpGateway
    ↓
Master Job
    ↓
Worker.Calculate            // synchronous brpc
    ↓
Plugin.Calculate            // synchronous brpc
    ↓
Plugin Executor
```

异步只存在于 Master：

```text
sync:
HTTP → JobService::Run → Worker → Plugin → HTTP

async:
HTTP → JobRegistry + JobExecutor
                ↓
          JobService::Run
                ↓
             Worker
                ↓
             Plugin
```

最终不再存在：

```text
Master Job
+
Worker Task lifecycle
+
Plugin Execution lifecycle
```

三层并行状态机。

---

# 2. V3 对上一轮审查的处理结果

## 2.1 直接采纳

```text
阶段迁移：
    新入口先建立 → 消费者切换 → 旧入口删除

Plugin ABA：
    复用现有 instance_id 做最小 fencing

Worker 预留：
    ReserveWorker() 复用现有 NotFound / Unavailable 区分

Worker active：
    选择 + active++ 原子完成
    Reservation 只释放其捕获的 Worker slot

HTTP：
    必须先按当前真实代码/E2E 冻结外部合同
    已知 job_id 不允许擅自改成 id

Schema：
    v5 必须基于真实 v4 单表五字段生成
    必须有明确迁移 SQL、user_version 和备份回滚

复合身份启用：
    Schema 可先升级
    新 subtype / duplicate id 最后启用
```

## 2.2 采纳问题，但收敛解决方案

```text
Plugin instance:
    复用 instance_id
    但它只是 runtime fencing token
    不属于 PluginKey
    不进入 Master / RuntimeDb / HTTP / plugin.db

HTTP JSON：
    冻结当前真实合同
    不直接照搬审查者重新设计的一套响应 JSON

Schema SQL：
    必须精确
    但只能基于当前 v4 字段生成，不凭空增加字段
```

## 2.3 明确不采纳

```text
CalculateCode
    不增加

RegisterPluginDisposition
    不增加

CalculateResponse.result_json
    不采用
    固定为 success + data + message

为 dcpctl 恢复 Plugin PID/endpoint 上报
    不做

通用 Lease / generation / instance framework
    不恢复
```

## 2.4 9c3500c 基线对账结论

V3 的阶段描述必须区分“基线已有”“适配复用”“真正新增”和“最终删除”，不得把已有能力重新实现一遍。

| 分类 | 9c3500c 基线能力或本轮工作 |
|---|---|
| 基线已有 | HTTP→Master→Worker→Plugin 同步 Calculate 链 |
| 基线已有 | route-key `calculate/jobs` HTTP、legacy id 解析及 404/409 歧义处理 |
| 基线已有 | `WorkerRouteSelectionStatus::kReady/kNotFound/kUnavailable` |
| 基线已有 | Worker `endpoint + instance_id` fencing |
| 基线已有 | Plugin 以 `instance_id` 为主索引、endpoint 唯一索引及条件 Evict/健康更新 |
| 基线已有 | Worker 本地 capacity gate、JobRegistry 终态与结果字节预算 |
| 适配复用 | Plugin v2 Calculate Provider 复用现有 Plugin Runtime/Executor |
| 适配复用 | Worker v2 Calculate Provider 复用现有 TaskService/PluginClient/capacity gate |
| 适配复用 | Master v2 Calculate Client 与 `JobService::Run` 复用现有同步业务链 |
| 真正新增 | Plugin/Worker Probe、注册全局串行器、Probe 后原子提交 endpoint owner |
| 真正新增 | 选择与 `active++` 原子完成的 `ReserveWorker()` 及 RAII `WorkerReservation` |
| 真正新增 | `ReportPlugins`、有界 `JobExecutor`、cpp-httplib `HttpServer`、PluginKey v5 |
| 最终删除 | 旧 Start/Get、Execution/Task 状态机、JobEvent、Snapshot、旧发现 HTTP |

阶段仍然遵守 Add→Switch→Delete，但 R03、R05、R07 的含义是建立 v2 seam、复用既有实现并切换消费者，
不是重新建设一条同步执行链。

---

# 3. 核心设计原则

## 3.1 字段必须有真实消费者

每个字段必须回答：

```text
谁读？
为什么读？
读完会改变什么行为？
```

没有真实机器行为的字段不得加入协议。

---

## 3.2 状态只在真正拥有它的层存在

```text
JobState
    → Master

Worker active/capacity
    → Master WorkerService

Plugin endpoint/instance/heartbeat
    → Worker PluginDirectory

Plugin algorithm execution
    → Plugin 当前同步调用栈
```

不得重复：

```text
Job state
Task state
Execution state
```

描述同一次计算。

---

## 3.3 message 只给人看

所有：

```text
success + data + message
```

中的 `message` 只能用于：

```text
日志
诊断
用户错误提示
```

禁止：

```cpp
if (message == "worker capacity exceeded") {
    ...
}
```

如果未来出现真实机器分支，再新增最小结构化字段。

---

## 3.4 新路径先建立，旧路径最后删除

任何跨进程 seam 改造必须：

```text
Provider 增加新入口
    ↓
新入口测试通过
    ↓
Consumer 切换
    ↓
新链路回归通过
    ↓
确认旧入口无生产消费者
    ↓
删除旧入口
```

不能：

```text
先删除 Provider 旧入口
再等下一阶段 Consumer 改
```

---

# 4. 状态与身份权威

| 事实 | 唯一权威 |
|---|---|
| Plugin 静态定义 | `plugin.db` |
| Plugin 逻辑身份 | `PluginKey(type, subtype, id)` |
| Plugin 描述名 | `name` |
| Plugin runtime 目录 | Worker `PluginDirectory` |
| Plugin runtime 网络位置 | `endpoint` |
| Plugin runtime 防陈旧 token | Plugin `instance_id` |
| Worker 当前运行实例 | `endpoint + instance_id` |
| Worker capacity / active | Master `WorkerService` |
| Master Job | `JobRegistry / JobService` |
| Worker 对 Master 的逻辑能力 | `ReportPlugins` 当前完整集合 |
| 运维投影 | `plugin_runtime.db` |
| OS 进程事实 | systemd / pidfile / OS |

RuntimeDb 不参与：

```text
路由
在线判定
capacity
Job
Master restart 业务恢复
```

---

# 5. Plugin 逻辑身份

## 5.1 Proto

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

## 5.2 PluginKey

```text
PluginKey = (type, subtype, id)
```

`subtype == ""`：

```text
没有 subtype
```

允许：

```text
model/acoustic/12
model/route/12
host/12
```

因此：

```text
id 不再全局唯一
```

## 5.3 name

```text
展示/描述字段
不参与 identity
不参与 route
```

同一 PluginKey 的多个 runtime 要求 name 一致。

---

# 6. subtype 规范

非空 subtype 必须满足：

```text
[a-z0-9][a-z0-9_-]{0,63}
```

即：

```text
长度 1～64
小写 ASCII
数字
_
-
```

禁止：

```text
/
\
空格
.
%
中文
大小写混用
```

空字符串：

```text
合法
表示无 subtype
```

HTTP path：

```text
percent-decode
↓
语法校验
↓
构造 PluginKey
```

禁止 percent-encoding 绕过 path 字符限制。

### 解决方案逻辑

subtype 是业务可扩展值，因此 DCP 不应该建立：

```text
Acoustic
Route
XXX
```

公共枚举。

但 subtype 同时进入：

```text
URL
route key
安装目录
数据库主键
```

所以必须限制“语法”，否则一个 `/` 就能同时破坏多个边界。

因此：

```text
不限制业务值集合
但限制 machine identifier 语法
```

是最小约束。

---

# 7. route key

统一由：

```cpp
std::string MakeRouteKey(const PluginKey&);
```

生成。

规则：

```text
subtype != "":
    type/subtype/id

subtype == "":
    type/id
```

禁止各模块自己拼字符串。

`route_key`：

```text
是 PluginKey 的派生查找键
不是第二份身份权威
```

---

# 8. Plugin runtime 与 instance_id

## 8.1 最终定义

```text
Plugin logical identity
    = PluginKey

Plugin runtime address
    = endpoint

Plugin runtime fencing token
    = instance_id
```

`instance_id` 复用现有运行时字段，每次 Plugin 进程启动生成一次 UUID。注册重试、Probe 和 Heartbeat 使用同一个值。

它只存在于：

```text
Worker ↔ Plugin Register
Worker ↔ Plugin Heartbeat
Worker → Plugin Probe
Worker Directory runtime token
Calculate stale failure eviction
Heartbeat stale touch
timeout stale eviction
```

不进入：

```text
PluginKey
route key
Master
ReportPlugins
RuntimeDb
HTTP
plugin.db
安装目录
```

---

# 9. 为什么 endpoint 需要搭配 instance_id

V2 的：

```text
endpoint 删除前禁止复用
```

不能解决删除后的旧在途请求。

竞态：

```text
旧 Plugin A:
    endpoint = X

A1 Calculate 在途
A2 Calculate 在途

A1:
    transport failure
    → Worker Remove(X)

新 Plugin B:
    endpoint = X
    → Register
    → Directory 现在 X = B

旧 A2:
    随后 transport failure
    → 如果仍 Remove(X)
    → 误删 B
```

旧 heartbeat 也一样：

```text
B 已经注册
旧 A heartbeat 晚到
→ 如果仅 Touch(X)
→ 错误刷新 B 的 lastHeartbeat
```

V3 使用：

```text
endpoint + instance_id
```

做条件更新：

```cpp
bool Touch(const RuntimeToken&);
bool Remove(const RuntimeToken&);
```

其中：

```cpp
struct RuntimeToken
{
    std::string endpoint;
    std::string instanceId;
};
```

只有 Directory 当前 runtime：

```text
endpoint 相同
且
instance_id 相同
```

才允许修改。

因此：

```text
旧 RPC failure
旧 heartbeat
旧 timeout callback
```

都不能影响新 runtime。

### 解决方案逻辑

不用 instance_id 的替代方案至少需要：

```text
endpoint quarantine
+
在途 RPC 引用计数
+
最大 RPC/network 延迟约束
+
延迟 endpoint reuse
```

复杂度更高。

`instance_id` 有且只有一个真实消费者：

```text
stale operation fencing
```

因此它符合“字段必须有真实消费者”的原则，并不意味着恢复：

```text
Lease
generation
instance framework
```

---

# 10. Worker ↔ Plugin 可验证注册

## 10.1 RegisterPlugin

```proto
message RegisterPluginRequest
{
    Plugin plugin = 1;
    string endpoint = 2;
    string instance_id = 3;
}

message RegisterPluginResponse
{
    bool success = 1;
    string message = 2;
}
```

不增加：

```text
RegisterPluginDisposition
```

---

## 10.2 注册串行器

Worker 的 `PluginRegistrationService` 拥有一个专用 `bthread::Mutex m_registrationMutex`。它只串行化低频注册，不阻塞
Heartbeat、Calculate 或 Directory 读取。

Plugin 启动顺序固定为：

```text
生成 instance_id
↓
启动 PluginRuntimeService
↓
RegisterPlugin
↓
注册成功后启动 Heartbeat
```

每个 `RegisterPlugin` 都执行完整流程，包括看似幂等的同 instance 请求：

```text
lock registration mutex
↓
Probe(request.endpoint)
↓
Probe.PluginKey == request.PluginKey
Probe.instance_id == request.instance_id
↓
Directory.ReplaceVerified(PluginKey, endpoint, instance_id)
↓
unlock
```

Probe 使用有界 deadline。等待 Probe 时不持有 Directory mutex，Directory 只在 `ReplaceVerified` 的短临界区内加锁。

Probe 失败或任一字段不匹配：

```text
success=false
message=具体原因
Directory 不变
```

`PluginDirectory` 在 Worker 生命周期内保留 endpoint owner：

```text
endpoint 第一次验证成功
→ owner = PluginKey

同 endpoint + 同 PluginKey + 新 instance
→ 允许替换 runtime

同 endpoint + 不同 PluginKey
→ 拒绝注册
```

runtime 超时或被条件淘汰时，endpoint owner 不删除；只在 Worker 进程重启时清空。因此 endpoint 不会在同一 Worker
生命周期内从一个 PluginKey 变成另一个 PluginKey。

全局串行器比 endpoint lock map 或 registration ticket 更小。注册不是高频路径，不为它增加额外生命周期和并发状态。

## 10.3 替换后的条件操作

Directory 中的 runtime token 仍为 `endpoint + instance_id`。旧 instance 后续的 Heartbeat、Remove 和 Timeout 均必须携带
token，只有与当前条目完全匹配时才能修改 Directory。

---

# 11. 为什么不增加 RegisterPluginDisposition

审查建议：

```text
ACCEPTED
IDEMPOTENT
REPLACED
REJECTED
```

但 Plugin 客户端实际行为只有：

```text
成功
    → 进入/继续 heartbeat

失败
    → 记录 message / retry
```

对调用方不存在：

```text
ACCEPTED 时做 A
REPLACED 时做 B
IDEMPOTENT 时做 C
```

所以 enum 没有真实消费者。

### 解决方案逻辑

内部 Worker 日志可以记录：

```text
accepted
idempotent
replaced
```

但没必要把这些实现细节升级成跨进程协议。

因此：

```text
bool success + message
```

更合适。

---

# 12. Plugin Heartbeat

```proto
message PluginHeartbeatRequest
{
    string endpoint = 1;
    string instance_id = 2;
}

message PluginHeartbeatResponse
{
    bool registered = 1;
}
```

Worker：

```text
找到 endpoint + instance
    → Touch
    → registered=true

不存在或 instance 不匹配
    → 不 Touch
    → registered=false
```

Plugin 收到：

```text
registered=false
```

执行：

```text
RegisterPlugin
```

---

# 13. Probe

`9c3500c` 只有旧 `Handshake/HealthCheck` 和周期健康探测，没有以下新 `Probe` RPC；本节属于真实增量能力。

```proto
message ProbeRequest
{
}

message ProbeResponse
{
    Plugin plugin = 1;
    string instance_id = 2;
}
```

Worker 注册时验证：

```text
请求 PluginKey
请求 instance
↓
Probe 实际 PluginKey
Probe 实际 instance
↓
完全一致
↓
接受
```

Probe 取代：

```text
Handshake
protocol_version
contract_digest
expected_instance_id
```

### 解决方案逻辑

Worker 只需要确认两个事实：

```text
endpoint 可达
endpoint 确实是刚才声明的 runtime
```

PluginKey + instance 足够。

没有当前业务消费者需要：

```text
contract digest
protocol version
capability list
```

因此不保留。

---

# 14. Plugin Calculate

```proto
message PluginCalculateRequest
{
    string data = 1;
}

message PluginCalculateResponse
{
    bool success = 1;
    string data = 2;
    string message = 3;
}
```

Worker 已经选择具体 runtime，所以请求不重复：

```text
route_key
Plugin
type
subtype
id
endpoint
instance_id
```

Calculate 的执行身份是 `PluginKey`，不是进程 instance。同 PluginKey 的新 instance 是等价 runtime；endpoint owner
不变量保证它不会变成另一个 PluginKey。因此 Calculate 不携带 instance 字段。

---

# 15. Calculate 统一结果语义

Master→Worker 与 Worker→Plugin 都坚持最小结果：

```text
success + data + message
```

Worker：

```proto
message WorkerCalculateRequest
{
    string route_key = 1;
    string data = 2;
}

message WorkerCalculateResponse
{
    bool success = 1;
    string data = 2;
    string message = 3;
}
```

统一语义：

```text
Controller::Failed()
    = 当前 RPC transport failure

Controller OK + success=false
    = 对端正常收到并处理，但计算未成功

Controller OK + success=true
    = data 为计算结果
```

当前 `data` 的内容合同：

```text
JSON text
```

但字段仍命名：

```text
data
```

而不是：

```text
payload_json
result_json
```

---

# 16. 为什么不增加 CalculateCode

当前真正需要不同机器动作的错误，大多数由发现错误的层自己知道：

```text
HTTP JSON 非法
    → Gateway 400

Plugin/route 不存在
    → Master Reserve/lookup 404

route 存在但无 capacity
    → Master Reserve 503

Master→Worker transport fail
    → Master Controller::Failed()
    → sync HTTP 503
    → 已受理 async Job Failed

Plugin transport fail
    → Worker Controller::Failed()
    → 条件 Remove(runtime token)
    → Calculate success=false

Plugin 算法失败
    → success=false + message
```

Master 当前不需要区分：

```text
Plugin 输入非法
算法不收敛
Worker 内部计算失败
```

来执行不同自动行为。

### 解决方案逻辑

如果加入：

```text
INVALID_ARGUMENT
UNAVAILABLE
EXECUTION_FAILED
...
```

但所有分支最终仍然：

```text
Job Failed
```

那就是没有消费者的分类。

所以 V3：

```text
不增加 CalculateCode
不解析 message
```

未来真实需求出现时再加。

---

# 17. Worker runtime identity

`9c3500c` 已存在 `WorkerSession{endpoint, instanceId}`、注册实例匹配、调度目标携带 instance 和条件失效逻辑。
V3 不新建第二套 Worker session 概念，只把现有能力迁移到 v2 字段名并补齐 Probe/Heartbeat/ReportPlugins。

Worker 每次启动复用现有字段：

```text
instance_id
```

Worker runtime：

```text
endpoint + instance_id
```

Master 使用同样的条件操作：

```cpp
struct WorkerRuntimeToken
{
    std::string endpoint;
    std::string instanceId;
};

bool TouchWorker(const WorkerRuntimeToken&);
bool RemoveWorker(const WorkerRuntimeToken&);
```

只用于：

```text
RegisterWorker
Worker Probe
Heartbeat
ReportPlugins
Master stale-instance fencing
```

不进入：

```text
PluginKey
route
HTTP
RuntimeDb 主键
```

---

# 18. Master ↔ Worker 控制协议

## 18.1 RegisterWorker

```proto
message RegisterWorkerRequest
{
    string endpoint = 1;
    string instance_id = 2;
    uint32 capacity = 3;
}

message RegisterWorkerResponse
{
    bool success = 1;
    string message = 2;
}
```

每个 Worker 提供：

```proto
message WorkerProbeRequest
{
}

message WorkerProbeResponse
{
    string instance_id = 1;
    uint32 capacity = 2;
}
```

Master 的 `WorkerRegistrationService` 使用一个专用 `bthread::Mutex m_registrationMutex` 串行化所有 Worker 注册。

Worker 启动顺序固定为：

```text
生成 instance_id
↓
启动 WorkerExecutionService
↓
RegisterWorker
↓
注册成功后启动 Heartbeat / ReportPlugins
```

注册处理流程为：

```text
lock registration mutex
↓
WorkerProbe(request.endpoint)
↓
Probe.instance_id == request.instance_id
Probe.capacity == request.capacity
↓
新建 WorkerSlot
↓
原子替换索引中的 slot
↓
unlock
```

Probe 使用有界 deadline，且等待 RPC 时不持有 WorkerService mutex。失败或不匹配时不修改索引。

同 instance 也重新 Probe，只有 endpoint 当前真实运行的 Worker 与请求一致才返回幂等成功。旧 slot 移出索引后，仅由既有
`WorkerReservation` 继续持有。

---

## 18.2 Worker Heartbeat

```proto
message WorkerHeartbeatRequest
{
    string endpoint = 1;
    string instance_id = 2;
}

message WorkerHeartbeatResponse
{
    bool registered = 1;
}
```

只做：

```text
当前 instance 存在？
+
刷新 lastHeartbeat
```

不携带：

```text
plugins
active
capacity
revision
timestamp
```

---

## 18.3 ReportPlugins

```proto
message ReportPluginsRequest
{
    string endpoint = 1;
    string instance_id = 2;
    repeated Plugin plugins = 3;
}

message ReportPluginsResponse
{
    bool success = 1;
    string message = 2;
}
```

Master 只接受：

```text
endpoint 当前 instance == request.instance_id
```

否则拒绝旧报告。

Report 内容是：

```text
该 Worker 当前完整逻辑 Plugin 能力集合
```

不是增量事件。

---

# 19. ReportPlugins 并发模型

Worker 维护：

```text
reporting
dirty
```

规则：

```text
同一时刻只允许一个 RPC 在途
```

能力变化：

```text
0 endpoint → 1 endpoint
    dirty=true

1 → 2
    不变

2 → 1
    不变

1 → 0
    dirty=true
```

报告期间再次变化：

```text
dirty=true
```

报告完成：

```text
如果 dirty
    → 发送最新完整集合
```

失败：

```text
保留 dirty
→ retry 最新状态
```

不增加：

```text
revision
accepted_revision
master_epoch
```

---

# 20. Worker 预留接口

`9c3500c` 已经通过：

```cpp
enum class WorkerRouteSelectionStatus
{
    kReady,
    kNotFound,
    kUnavailable
};
```

区分：

```text
route 不存在
和
route 存在但无 capacity
```

因此 V3 不增加等价的 `ReserveStatus`。真实增量是把当前只读选择升级为“选择 + `active++`”原子预留，
同时保留既有状态枚举和 404/503 控制流语义。目标接口为：

```cpp
struct WorkerReservationResult
{
    WorkerRouteSelectionStatus status = WorkerRouteSelectionStatus::kNotFound;
    std::optional<WorkerReservation> reservation;
};

WorkerReservationResult ReserveWorker(std::string_view routeKey);
```

语义：

```text
kReady
    → reservation 有值

kNotFound
    → 当前无在线 Worker 声明 route
    → HTTP 404

kUnavailable
    → route 存在，但所有候选 Worker 无可用 capacity
    → HTTP 503
```

---

# 21. 为什么保留结构化路由状态而不增加 CalculateCode

两者区别：

```text
WorkerRouteSelectionStatus
    调用方必须根据状态做不同动作

CalculateCode
    当前调用方没有不同机器动作
```

真实代码会：

```cpp
switch (result.status) {
case WorkerRouteSelectionStatus::kReady:
    ...
case WorkerRouteSelectionStatus::kNotFound:
    // 404
case WorkerRouteSelectionStatus::kUnavailable:
    // 503
}
```

因此现有 `WorkerRouteSelectionStatus` 有明确消费者，应直接复用。不得仅为 `ReserveWorker()` 改名再引入一套
`Ok/NotFound/Unavailable` 等价枚举。

### 解决方案逻辑

不是：

```text
看到错误就加 enum
```

而是：

```text
调用方存在不同控制流
才加 enum
```

这与“不要造错误体系”原则一致。

---

# 22. WorkerSlot 与 active

当前 `SelectWorker()` 已读取 Worker snapshot 中的 `activeTasks/maxTasks` 并区分满载，但选择后不会在同一临界区执行
`active++`。以下 `WorkerSlot` 是对并发预留语义的增量实现，不是对现有状态分类的重写。

推荐：

```cpp
struct WorkerSlot
{
    std::string endpoint;
    std::string instanceId;
    std::uint32_t capacity = 0;
    std::atomic<std::uint32_t> active{0};
};
```

`WorkerService` 索引持有：

```text
shared_ptr<WorkerSlot>
```

Worker instance replacement：

```text
旧 slot 从索引移除
新 slot 插入索引
```

旧 slot 如果仍有：

```text
WorkerReservation
```

则继续存活。

---

# 23. Reserve 原子性

`ReserveWorker()` 在同一个 WorkerService 临界区内：

```text
1. 找 route candidate
2. 过滤当前在线 slot
3. 检查 active < capacity
4. 选择 slot
5. active++
6. 构造 Reservation
7. 返回
```

禁止调用方：

```text
Select()
Increment()
...
Decrement()
```

拆开调用。

---

# 24. WorkerReservation

```cpp
class WorkerReservation
{
public:
    const std::string& Endpoint() const;
    WorkerRuntimeToken Token() const;

    WorkerReservation(WorkerReservation&&) noexcept;
    WorkerReservation& operator=(WorkerReservation&&) noexcept;

    ~WorkerReservation();

    WorkerReservation(const WorkerReservation&) = delete;
    WorkerReservation& operator=(const WorkerReservation&) = delete;

private:
    std::shared_ptr<WorkerSlot> m_slot;
};
```

析构：

```text
m_slot->active--
```

要求：

```text
不抛异常
只释放一次
move assignment 先释放自己原有 slot
```

旧 Worker instance 被替换：

```text
旧 Reservation
    → 旧 slot active--

新 instance
    → 新 slot active
```

不会错误减新 Worker active。

Master→Worker `Controller::Failed()` 时，调用方只能执行：

```text
WorkerService.RemoveWorker(reservation.Token())
```

当前索引中的 endpoint/instance 与 token 不同时必须 no-op。

### 解决方案逻辑

`shared_ptr`：

```text
解决 slot 生命周期
```

`atomic active`：

```text
解决跨线程 release
```

二者职责不同，不能认为用了 `shared_ptr` 就自动并发安全。

---

# 25. Worker 本地 capacity gate

Worker 仍然保留本地最终保护：

```text
running <= configured capacity
```

原因：

```text
Master restart
→ Master active 重置

但旧 Worker Calculate 可能仍在运行
```

因此：

```text
Master active
    = 调度预算

Worker gate
    = 最终执行安全边界
```

本地 gate 极端触发：

```text
success=false
message="worker capacity exceeded"
```

当前不透明换 Worker 重试。

---

# 26. Master Job

Job 只存在于 Master C++。

```cpp
enum class JobState
{
    Pending,
    Running,
    Succeeded,
    Failed
};
```

JobRecord 至少维护：

```text
id
state
data
message
createdAt
updatedAt
resultBytes
```

Proto 不定义：

```text
Job
JobState
JobResult
```

---

# 27. sync / async 唯一执行实现

唯一执行入口：

```text
JobService::Run
```

同步：

```text
Calculate
→ Run
→ 等待
→ 返回
```

异步：

```text
Submit
→ Registry
→ JobExecutor::TrySubmit
→ worker thread
→ Run
```

Worker、Plugin 完全不知道请求来自 sync 还是 async。

这是一次明确接受的行为变更：旧 async 在 `StartTask` 接收结果未知时，以同一 `job_id` 进入 reconcile 并重试
`StartTask`；新链没有可安全去重的异步下游执行 ID，因此每个已受理 Job 只执行一次 `Worker.Calculate` 调用，
不做透明 Worker retry。R00 必须先用 characterization test 固定旧行为，R08 再以本节合同显式替换，不能把该变化
误写成内部等价重构。

为了让“单次调用”成为真实合同，新 Master→Worker Calculate 和 Worker→Plugin Calculate 客户端都必须对本次
`brpc::Controller` 设置 `max_retry=0`；不能只删除应用层 reconcile，却继续由 brpc 自动重试可能已经到达对端的计算请求。

---

# 28. JobExecutor

Master 使用：

```text
固定线程数
+
有界队列
```

禁止：

```text
一个 async 请求一个 std::thread
```

队列满：

```text
TrySubmit=false
→ 不留下永久 Pending
→ HTTP 503
```

失败时机必须分开处理：

```text
TrySubmit 失败、请求尚未受理
    → HTTP 503
    → 不留下 Pending Job

TrySubmit 成功、HTTP 已返回 200，后台 Worker transport failure
    → Job 转 Failed
    → query 返回失败结果
    → 不可能再修改原 HTTP 响应为 503

同步 Calculate 的 Worker transport failure
    → 当前同步 HTTP 返回 503
```

---

# 29. JobRegistry

优先保留当前基线已有能力：

```text
并发锁
终态清理
结果字节预算
```

不要因为 Worker/Plugin 同步化就删除 Master 自己仍需要的资源控制。

至少保持：

```text
最大终态 Job 数
最大结果总字节
终态保留时间
```

达到预算：

```text
清理最旧终态 Job
```

Running Job 不因 retention 被删除。

---

# 30. Master Stop

推荐顺序：

```text
1. HTTP 停止接受新请求
2. JobService 拒绝新 Submit
3. JobExecutor 停止接收新任务
4. queued 未开始 Job → Failed
5. Running Job 等现有 RPC deadline 完成
6. Join JobExecutor
7. Stop Worker control/client
8. 关闭 RuntimeDb
```

当前不增加跨进程 Cancel RPC。

### 解决方案逻辑

没有 Plugin Cancel 能力时：

```text
“强制取消 Running”
```

只是表面状态变化，不能保证实际计算停下。

因此不伪造取消语义。

---

# 31. plugin.db 当前 v4 基线

当前已确认 v4 是单表五字段：

```text
plugin_id
plugin_type
name
package_version
enabled
```

并有：

```text
PRIMARY KEY(plugin_id)
UNIQUE(plugin_type, name, package_version)
PRAGMA user_version = 4
```

V3 不引入与当前业务无关的新列。

---

# 32. plugin.db Schema v5

V5 只为复合 PluginKey 做必要修改：

```sql
PRAGMA foreign_keys = ON;

BEGIN IMMEDIATE;

CREATE TABLE plugin (
    type            TEXT NOT NULL
                    CHECK (type IN ('model', 'host')),

    subtype         TEXT NOT NULL DEFAULT ''
                    CHECK (
                        subtype = ''
                        OR (
                            length(subtype) BETWEEN 1 AND 64
                            AND substr(subtype, 1, 1) GLOB '[a-z0-9]'
                            AND subtype NOT GLOB '*[^a-z0-9_-]*'
                        )
                    ),

    id              INTEGER NOT NULL
                    CHECK (id > 0),

    name            TEXT NOT NULL
                    CHECK (
                        length(name) > 0
                        AND name = trim(name)
                    ),

    package_version TEXT NOT NULL
                    CHECK (
                        length(package_version) > 0
                        AND package_version = trim(package_version)
                    ),

    enabled         INTEGER NOT NULL
                    CHECK (enabled IN (0, 1)),

    PRIMARY KEY (type, subtype, id),
    UNIQUE (type, name, package_version)
);

PRAGMA user_version = 5;

COMMIT;
```

说明：

```text
plugin_id → id
plugin_type → type
新增 subtype
其余三个 v4 字段原样保留
```

---

# 33. 004_to_005.sql

推荐迁移 SQL：

```sql
-- plugin.db Schema v4 -> v5

PRAGMA foreign_keys = OFF;
BEGIN IMMEDIATE;

CREATE TABLE plugin_v5 (
    type            TEXT NOT NULL
                    CHECK (type IN ('model', 'host')),

    subtype         TEXT NOT NULL DEFAULT ''
                    CHECK (
                        subtype = ''
                        OR (
                            length(subtype) BETWEEN 1 AND 64
                            AND substr(subtype, 1, 1) GLOB '[a-z0-9]'
                            AND subtype NOT GLOB '*[^a-z0-9_-]*'
                        )
                    ),

    id              INTEGER NOT NULL
                    CHECK (id > 0),

    name            TEXT NOT NULL
                    CHECK (
                        length(name) > 0
                        AND name = trim(name)
                    ),

    package_version TEXT NOT NULL
                    CHECK (
                        length(package_version) > 0
                        AND package_version = trim(package_version)
                    ),

    enabled         INTEGER NOT NULL
                    CHECK (enabled IN (0, 1)),

    PRIMARY KEY (type, subtype, id),
    UNIQUE (type, name, package_version)
);

INSERT INTO plugin_v5 (
    type,
    subtype,
    id,
    name,
    package_version,
    enabled
)
SELECT
    plugin_type,
    '',
    plugin_id,
    name,
    package_version,
    enabled
FROM plugin;

DROP TABLE plugin;
ALTER TABLE plugin_v5 RENAME TO plugin;

PRAGMA user_version = 5;
COMMIT;
PRAGMA foreign_keys = ON;
```

---

# 34. Schema 迁移安全

继续沿用现有 v4 迁移已经形成的安全做法：

```text
明确版本图
同目录一致性副本
完整校验
备份旧 DB
原子替换
```

升级前：

```text
current user_version == 4
完整读取旧 identity 集合
```

迁移后：

```text
user_version == 5
integrity_check == ok
每条旧记录映射为：
(plugin_type, "", plugin_id, name, package_version, enabled)
```

回滚：

```text
回滚二进制
+
恢复迁移前 v4 backup
```

不要求旧 binary 直接读 v5。

---

# 35. Schema 先升级，功能后启用

R01 建完 v5 后，迁移期间仍执行：

```text
subtype == ""
且
id 继续保持全局唯一
```

直到：

```text
Plugin
Worker
Master
HTTP
部署
```

全部切到复合身份。

最终清理阶段完成后才允许：

```text
subtype != ""
不同 PluginKey 复用相同 id
```

### 解决方案逻辑

数据库比旧 RPC 更早支持复合身份没有问题。

问题只在于：

```text
旧 RPC 无法表达 subtype
```

因此使用：

```text
Schema capability
≠
Feature enable
```

分离迁移。

这样每个中间版本仍可运行。

---

# 36. PluginIdentityResolver

当前 resolver 查询仍以：

```text
(type, name, package_version)
```

定位静态 Plugin。

v5 返回：

```text
PluginKey
enabled
```

即：

```text
type
subtype
id
```

不再只返回单独 `plugin_id`。

如果：

```text
enabled == 0
```

仍拒绝服务模式启动。

---

# 37. 复合身份贯穿部署

安装目录统一：

```text
有 subtype:
    plugins/{type}/{subtype}/{id}/

无 subtype:
    plugins/{type}/{id}/
```

例如：

```text
plugins/model/acoustic/12/
plugins/model/route/12/
plugins/host/12/
```

同一规则必须传播：

```text
package
install
upgrade
uninstall
plugin config
日志路径（如果按实例划分）
pidfile（如果仍按 Plugin 生成）
systemd instance
dcpctl
```

禁止任何部署代码继续假定：

```text
id 全局唯一
```

---

# 38. HTTP 重构原则

HTTP 技术栈：

```text
cpp-httplib
+
nlohmann/json
```

内部 RPC：

```text
brpc
+
protobuf
```

`httplib::*` 只能出现在：

```text
master/Http/
```

不得进入：

```text
JobService
WorkerService
JobRegistry
common
worker
plugins
```

---

# 39. HTTP 外部合同冻结原则

V3 不重新发明已有 HTTP JSON。

R00 必须以当前：

```text
master_http.proto
HttpGateway
MasterHttpServiceTest
http-e2e
```

建立 characterization tests。

已知必须保持的一点：

```text
异步任务字段名是 job_id
不能擅自改为 id
```

其他现有字段是否保留：

```text
code
message
found
job_id
status
progress
result
error_message
```

必须以当前代码真实行为为准。

### 解决方案逻辑

内部架构重构的目标是：

```text
换 seam
简化执行链
```

本轮已授权删除 `/api/dcp/v1/algorithms` 和 `/api/dcp/v1/models`。除此之外，不得：

```text
顺手重新设计外部 API
```

所以：

```text
先 snapshot 当前合同
再用 cpp-httplib 复现
```

比凭文档重新设计更安全。

---

# 40. 现有 HTTP 路径处理

以下现存路径继续作为本轮兼容合同：

```text
现有 jobs/calculate
现有 jobs/status / job query
```

两个旧能力发现接口本轮直接删除：

```text
GET /api/dcp/v1/algorithms
GET /api/dcp/v1/models
ListAlgorithms
ListModels
AlgorithmInfo HTTP 展示投影
ModelInfo HTTP 展示投影
capabilities 汇总链路
model_info_json 上报与传递链路
```

不增加：

```text
AlgorithmAvailability
ModelMetadata
ReportedModel
任何仅为兼容旧 algorithms/models 接口存在的 Proto 字段或业务类型
```

R00 记录它们的当前行为仅用于确认删除范围，不将它们纳入新 HttpServer 兼容 golden
contract。R10 完成切换后，两个路径均不再注册并返回 404。

## 40.1 统一 Plugin 发现接口

新增：

```http
GET /api/dcp/v1/plugins
```

只返回 Master 当前从在线 Worker `ReportPlugins` 得到的逻辑 Plugin。多个 Worker 上报同一 `PluginKey`
时去重，并按 `type`、`subtype`、`id` 稳定排序。

响应：

```json
{
  "plugins": [
    {
      "type": "model",
      "subtype": "acoustic",
      "id": 12,
      "name": "Bellhop 声场模型",
      "route_key": "model/acoustic/12"
    }
  ]
}
```

`route_key` 必须由 `MakeRouteKey(PluginKey)` 生成。不返回：

```text
online_worker_count
capacity
endpoint
instance_id
capabilities
model_info_json
package_version
enabled
```

---

# 41. 既有 route-key HTTP 的复用与 subtype 扩展

`9c3500c` 已存在 `/api/dcp/v1/plugins/{route_key}/calculate`，本轮不得重新实现其业务语义。cpp-httplib
Adapter 复现现有行为，并把复合 PluginKey 明确映射为：

```http
POST /api/dcp/v1/plugins/{type}/{subtype}/{id}/calculate
POST /api/dcp/v1/plugins/{type}/{id}/calculate
```

Body：

```text
原始 Plugin JSON object
```

Gateway：

```text
验证 JSON object
但内部 data 使用原始 body string
```

不做无意义：

```text
parse
→ dump
→ 改写 JSON
```

---

# 42. 既有 async HTTP 的复用与 subtype 扩展

`9c3500c` 已存在 `/api/dcp/v1/plugins/{route_key}/jobs`。本轮保留其外部合同，并支持复合 PluginKey 路径：

```http
POST /api/dcp/v1/plugins/{type}/{subtype}/{id}/jobs
POST /api/dcp/v1/plugins/{type}/{id}/jobs
```

返回字段必须使用：

```text
job_id
```

不能改为：

```text
id
```

其他响应外壳：

```text
由 R00 characterization 冻结
```

---

# 43. Legacy HTTP

现有 legacy：

```text
id + input_payload(object)
```

继续由 `HttpGateway` 单点适配。

严格：

```text
input_payload 必须 JSON object
```

不接受：

```text
stringified JSON
```

不新增：

```text
payload alias
```

进入 JobService 后只留下：

```text
routeKey
data
```

---

# 44. legacy id 歧义

`9c3500c` 已经区分 legacy id 的 0、1、多 route-key 匹配，并将多匹配映射为 409。本轮复用该逻辑；
v5 启用重复 id 后只需把匹配键扩展为完整 `PluginKey`，不得再实现第二套歧义判断。

v5 允许：

```text
model/acoustic/12
model/route/12
host/12
```

legacy 只有：

```text
id=12
```

因此：

```text
匹配 0
    → 404

匹配 1
    → 执行

匹配 >1
    → 409
    → 提示使用新 route-key URL
```

不静默选择某个 type/subtype。

---

# 45. HTTP path 参数

## type

只接受：

```text
model
host
```

大小写不自动纠正。

## subtype

按第 6 节。

## id

只接受：

```text
十进制正整数
1 .. INT64_MAX
```

拒绝：

```text
+
-
空格
小数
十六进制
溢出
```

## job_id

继续使用项目现有 UUID 校验规则。

---

# 46. HTTP 请求基础合同

本轮不新增 Content-Type 政策。R00 用 characterization tests 冻结现有 Gateway 对缺失、`application/json` 和其他
Content-Type 的真实行为，新 HttpServer 原样复现。

保留的请求内容合同：

```text
Calculate 空 body:
    400

new raw body:
    必须 JSON object

legacy input_payload:
    必须 JSON object
```

Plugin 业务字段由 Plugin 自己校验，Gateway 不建立业务字段白名单。

---

# 47. HTTP status 的最小映射

这些状态码只是 HttpGateway Adapter 对现有可观测行为的复现，不进入 Worker/Plugin Proto，不建立新领域错误体系。

R00 以当前实现为权威冻结映射。已知保持：

```text
400
    请求/path/JSON 非法

404
    route/plugin/job 不存在

409
    legacy id 歧义

503
    route 存在但无 Worker capacity
    sync Master→Worker transport failure
    async queue full

504
    已有 timeout 映射

200
    sync 成功
    async submit 成功
    正常 query
    Plugin 发现成功

500
    下游正常返回 success=false
    或内部无法形成有效结果
```

不要求 Worker/Plugin 为 HTTP status 增加 CalculateCode。

---

# 48. HTTP data 输出

内部：

```text
Job.data
CalculateResponse.data
```

当前约定为 JSON text。

Gateway：

```text
parse data
→ HTTP result 真实 JSON value/object
```

禁止：

```json
{
  "result": "{\"x\":1}"
}
```

成功时 data 非法：

```text
内部错误
```

不得静默：

```text
result={}
```

---

# 49. cpp-httplib 依赖合同

R00 从项目配置的 ConanCenter remote 下载当时最新稳定版。解析后必须在 `conanfile.py` 写入精确版本，禁止浮动版本范围。

本文档修订时 ConanCenter 的最新稳定版是：

```text
cpp-httplib/0.47.0
```

R00 必须在当前实际 Conan/offline 环境验证：

```text
package recipe 可获得
CMake target 名
精确版本已进入 Conan 缓存
离线缓存可构建
Debug/Release 均通过
```

当前仓库的默认 `scripts/build.sh` 会自动使用 `.offline-env/conan-home`、设置 `DCP_OFFLINE=1` 并执行
`--no-remote`；该缓存当前没有 cpp-httplib，且其中 conancenter remote 为 disabled。因此添加依赖后不能直接用默认
构建下载。R00 必须先执行依赖预置：

```text
1. 在联网 Conan home 查询 ConanCenter 当前稳定 recipe
2. 在 conanfile.py 写入精确版本
3. 使用联网 Conan home 为 Debug/Release 所需 profile 执行 conan install
4. conan cache save 生成可校验的缓存包
5. conan cache restore 到 .offline-env/conan-home
6. 恢复 --no-remote，分别验证离线 Debug/Release
```

联网阶段必须显式绕开默认离线 home，例如使用 `DCP_USE_OFFLINE_ENV=0` 或隔离的临时 `CONAN_HOME`；不得永久打开
离线构建环境的 remote。缓存包生成与恢复应复用项目现有 `prepare_source_cache.sh`/`build.sh --cache-restore`
机制，不新增另一套依赖分发流程。

如果当前 Conan recipe 的 target 与预期不同：

```text
以实际 recipe 导出的 target 为准
```

不得为了文档中的 target 名创建额外 wrapper。

引入理由：

```text
解除外部 HTTP 与 protobuf/brpc HTTP Service 的耦合
```

不是为了性能。

---

# 50. HttpServer 生命周期

```text
Start
    → 独立 server thread
    → listen

Stop
    → server.stop()

Join
    → join thread
```

Stop 后不重新：

```text
make_unique<httplib::Server>()
```

App 对象生命周期一次构建、一次启动、一次停止。

---

# 51. RuntimeDb

`plugin_runtime.db`：

```text
Master current state
→ best-effort projection
→ dcpctl
```

不允许：

```text
RuntimeDb
→ Worker routing
```

DB 写失败：

```text
记录日志
不影响 Calculate
不影响 Heartbeat
不影响路由
```

---

# 52. RuntimeDb 建议 Schema

## runtime_meta

```sql
CREATE TABLE runtime_meta (
    singleton INTEGER PRIMARY KEY CHECK(singleton = 1),
    owner_pid INTEGER NOT NULL,
    mode      TEXT NOT NULL,
    ready     INTEGER NOT NULL
);
```

`owner_pid`：

```text
保留
```

因为它由 Master 本地天然拥有，只用于判断投影所有者，不跨业务 RPC。

## worker_runtime

```sql
CREATE TABLE worker_runtime (
    endpoint TEXT PRIMARY KEY,
    status   TEXT NOT NULL,
    capacity INTEGER NOT NULL
);
```

不写 active。

## plugin_runtime

```sql
CREATE TABLE plugin_runtime (
    worker_endpoint TEXT NOT NULL,
    type            TEXT NOT NULL,
    subtype         TEXT NOT NULL DEFAULT '',
    id              INTEGER NOT NULL,
    name            TEXT NOT NULL,

    PRIMARY KEY(worker_endpoint, type, subtype, id)
);
```

不写：

```text
Plugin endpoint
Plugin instance_id
Plugin process_id
```

---

# 53. dcpctl 新观测语义

`dcpctl status plugins`：

```text
展示 Master 当前可见的逻辑 Plugin 能力
```

例如：

```text
TYPE    SUBTYPE    ID    NAME       WORKER          STATUS
MODEL   acoustic   12    sonar      10.0.0.1:9000  AVAILABLE
MODEL   route      12    planner    10.0.0.2:9000  AVAILABLE
```

`AVAILABLE`：

```text
Master 当前认为 Worker 提供该逻辑能力
```

不是：

```text
某个具体 Plugin PID 已确认存活
```

如果以后需要 endpoint/PID 诊断：

```text
增加独立 Worker diagnostics
```

不上传到 Master 业务协议。

---

# 54. dcpctl SQLite 读取

保持：

```text
dcpctl = Bash
```

改成：

```text
dcpctl
↓
DCP packaged sqlite3 CLI
↓
-readonly plugin_runtime.db
```

推荐：

```text
<PREFIX>/tools/sqlite3
```

删除：

```text
Python sqlite3 status dependency
```

C++ 生产代码仍使用 SQLite library，不调用 CLI。

---

# 55. 新 Proto 组织与 FQN

本轮使用全新 Proto，新旧源码共存时不复用任何旧 package 中的全限定名。最终文件与 package 固定为：

```text
Common/common_v2.proto
    package dcp.common.v2

MasterWorker/master_control_v2.proto
    package dcp.master.v2

MasterWorker/worker_execution_v2.proto
    package dcp.worker.v2

WorkerPlugin/plugin_registration_v2.proto
    package dcp.worker.v2

WorkerPlugin/plugin_runtime_v2.proto
    package dcp.plugin.v2
```

其中 `Plugin` 只在 `dcp.common.v2` 定义一次，其他 Proto 通过 import 复用。消息名使用语义前缀，例如 `PluginHeartbeatRequest` 和
`WorkerHeartbeatRequest`，不定义模糊的通用 `HeartbeatRequest`。

五个文件按 seam 与依赖方向拆分，不以减少文件数为目标。

最终 RPC Service 固定为：

```text
dcp.master.v2.MasterControlService
    RegisterWorker
    WorkerHeartbeat
    ReportPlugins

dcp.worker.v2.PluginRegistrationService
    RegisterPlugin
    PluginHeartbeat

dcp.worker.v2.WorkerExecutionV2Service
    WorkerProbe
    Calculate

dcp.plugin.v2.PluginRuntimeV2Service
    Probe
    Calculate
```

`brpc::Server` 除 FQN 外还按 `ServiceDescriptor::name()` 建立短名索引。旧服务短名已经分别占用
`WorkerExecutionService` 和 `PluginRuntimeService`；如果 v2 继续使用相同短名，即使 package 不同也无法在同一端口完成
Add→Switch 共存。因此这两个 v2 Service 显式带 `V2` 后缀；RPC 方法名和消息合同不变。

CMake generated target 固定为：

```text
dcp_protocol_common_v2
dcp_protocol_master_v2
dcp_protocol_worker_v2
dcp_protocol_plugin_v2
```

---

# 56. 新旧 Proto 共存原则

源码迁移期间允许：

```text
old generated target
+
new generated target
```

因为新协议使用 `*.v2` FQN，新旧 generated code 可以链入同一迁移二进制，不产生 C++ 符号或 Descriptor 冲突。

但禁止：

```text
runtime v1/v2 negotiation
LegacyProtocolAdapter
多版本 Handshake
```

生产部署仍：

```text
Master / Worker / Plugin 一起升级
```

---

# 57. Plugin 核心业务不保存 protobuf

RPC Adapter：

```text
Proto Plugin
↓ convert
PluginInfo / PluginKey
```

`PluginDirectory` 保存：

```text
C++ types
```

不长期保存：

```text
protobuf message
```

同理：

```text
brpc::Controller
```

不进入核心业务 service 接口。

---

# 58. PluginRuntime 同步化目标

最终：

```text
PluginRpc::Calculate
↓
PluginRuntime::Calculate
↓
Concurrency Permit
↓
Executor
```

保留：

```text
ModelExecutor
HostExecutor
本地 concurrency gate
```

删除最终生产路径：

```text
ExecutionId
ExecutionState
ExecutionRecord
StartExecution
GetExecution
execution queue
result polling
```

---

# 59. Worker Task 同步化目标

最终：

```text
TaskRpc::Calculate
↓
TaskService::Calculate
↓
PluginDirectory::Select
↓
PluginClient::Calculate
```

最终删除：

```text
TaskId
TaskState
StartTask
GetTask
Task store
poll
ReportJobEvent
```

---

# 60. 不保留 Unregister

Worker、Plugin 都不保留显式 Unregister RPC。

正常退出：

```text
停止 Heartbeat
```

异常退出：

```text
Heartbeat timeout
```

调用中死亡：

```text
transport failure
```

Plugin 有 instance fencing 后允许 endpoint 快速重启复用，不再有 stale failure 误删问题。

---

# 61. Heartbeat

默认建议：

```text
interval = 5s
timeout  = 15s
```

配置，不进入 Proto。

Heartbeat 只做：

```text
alive
registered
```

不携带：

```text
Plugin list
active
capacity
revision
```

---

# 62. Standalone

Standalone：

```text
Master + Worker 同进程部署
```

调用仍走：

```text
Master
↓ localhost brpc
Worker
↓ brpc
Plugin
```

不增加：

```text
LocalWorkerAdapter
StandaloneExecution
StandaloneTask
```

第三条执行链。

---

# 63. V3 可持续实施顺序总则

所有 seam 遵守：

```text
Add
→ Switch
→ Delete
```

不是：

```text
Delete
→ Hope next stage fixes
```

---

# 64. R00 — 基线对账、合同冻结与依赖预置

## 目标

进入任何业务代码修改前冻结：

```text
真实 HTTP 外部合同
真实 plugin.db v4→v5 合同
cpp-httplib build contract
baseline tests
旧 async reconcile 行为与新 async 单次执行语义
```

## 动作

```text
1. V3 文档纳入仓库
2. V1/V2 旧文档标记 superseded 或移出执行目录
3. worktree clean
4. 形成 §2.4 的 Already/Adapt/New/Delete 基线能力矩阵，并以源码与测试定位佐证
5. Debug 全量 PASS
6. Release 全量 PASS
7. 保存 baseline test count
8. 对现有 HTTP 路径建立 characterization tests
9. 冻结 job_id 等现有字段
10. 冻结旧 async 的 kIndeterminate/reconcile 行为，并确认 R08 按单次 Calculate 语义替换
11. 冻结 plugin_schema.sql v5 与 004_to_005.sql
12. 使用联网 Conan home 查询并下载当时最新稳定 cpp-httplib
13. 在 conanfile.py 固定解析出的精确版本
14. cache save/restore 到默认离线 home，验证实际 CMake target 与离线 Debug/Release 构建
```

## 退出条件

```text
所有合同测试存在
没有“以后再确认”的 HTTP 字段
v5 migration test 可独立运行
基线已有能力没有被列为待重复建设项
cpp-httplib 已进入默认离线缓存
async 受理前/受理后失败语义已有测试合同
```

---

# 65. R01 — PluginKey / Schema v5 / 部署键

## 新增

```text
PluginKey
PluginInfo
Subtype validation
MakeRouteKey
plugin.db v5
004_to_005.sql
Resolver v5
复合安装路径
package/install/uninstall 复合键能力
```

## 重要限制

此阶段：

```text
生产数据 subtype 仍全部 ""
id 仍保持全局唯一
```

旧 RPC 继续运行。

## 解决方案逻辑

先让：

```text
静态数据模型
```

具备新能力，再改：

```text
运行协议
```

但不提前启用旧协议无法表达的数据。

这样不会出现：

```text
DB 有 model/acoustic/12
旧 RPC 只能发送 id=12
```

的中间态错误。

---

# 66. R02 — 新 Proto target 只新增，不切流量

新增新：

```text
dcp.common.v2
dcp.master.v2
dcp.worker.v2
dcp.plugin.v2
```

包含：

```text
Plugin
Plugin instance
Worker instance
new Calculate
Heartbeat
Plugin Probe
Worker Probe
ReportPlugins
```

旧 Proto：

```text
全部保留
```

本阶段：

```text
不切任何生产路径
```

验收：

```text
新旧 generated code 同时编译
新旧 generated code 链入同一迁移二进制
无重复 protobuf Descriptor / C++ 符号
Proto unit test PASS
全量回归行为不变
```

---

# 67. R03 — Plugin 新 RPC Provider 建立

Plugin 端新增 v2 RPC Adapter：

```text
Probe
Calculate
新的 Register/Heartbeat client
```

其中只有 Probe 和新 v2 seam 是新增能力。`9c3500c` 已有 `PluginRuntime::CalculateExecution` 及底层 Executor；
新 `Plugin.Calculate` 必须委托现有同步执行实现，不得新增第二套算法执行、JSON 转换或错误映射逻辑。

但暂时保留旧：

```text
Handshake
HealthCheck
StartExecution
GetExecution
```

旧 Worker 仍可工作。

Plugin 新同步 Calculate 与旧 `CalculateExecution` 必须共享底层 Executor；`StartExecution/GetExecution` 在 R09 前保留，
仅服务旧 async 链。

### 解决方案逻辑

R03 的目标是：

```text
Provider 已具备新入口
```

不是：

```text
马上删除旧入口
```

这样 R03 自己可编译、可回归。

---

# 68. R04 — Worker 切换 Worker↔Plugin 新控制面

`9c3500c` 的 `PluginDirectory` 已经以 `instance_id` 为实例主索引，维护 endpoint→instance 唯一索引，并通过
`PluginLeaseToken/MatchesToken` 对 Evict 和健康结果做条件更新。R04 在此基础上演进，不建立并行目录或第二套 fencing。

切换：

```text
RegisterPlugin
Heartbeat
Probe
PluginDirectory endpoint owner 的 Probe 后原子提交/替换
PluginRegistrationService 全局注册串行器
```

建立：

```text
现有 PluginLeaseToken 向最终 RuntimeToken 的单线演进
Touch(token)
Remove(token)
```

如果最终类型重命名为 `RuntimeToken`，必须同期替换旧 `PluginLeaseToken`，迁移完成后不得保留两套等价 token。
真正新增的是“全局串行器持有期间 Probe，再原子确认/提交 owner”的线性化流程。

旧 Worker→Plugin 运行入口仍可保留到 R05 完成新 Calculate consumer。

必须增加：

```text
stale heartbeat test
stale failure test
same endpoint new instance replace test
delayed old Register after new Register test
concurrent Register reverse-completion test
Probe mismatch leaves Directory unchanged test
```

---

# 69. R05 — Worker 新 Calculate Provider 建立

新增 v2 Worker RPC Adapter，并复用基线已有实现：

```text
新 Worker.Calculate RPC → 现有 TaskService::Calculate
现有 TaskService::Calculate → 现有 PluginDirectory::Select
现有 PluginClient::Calculate → 新 Plugin.Calculate RPC
保留现有 Worker local capacity gate
```

不得重新实现 `TaskService::Calculate`、Plugin 选择或 capacity permit。R05 的交付物是 v2 Provider/Client seam 及映射测试，
不是一条新的 Worker 同步业务链。

旧：

```text
StartTask
GetTask
```

仍保留，供旧 Master 消费。

### 解决方案逻辑

此时 Provider：

```text
Worker
```

已经同时提供：

```text
旧 Start/Get
新 Calculate
```

所以 Master 可以在后续阶段安全切换。

---

# 70. R06 — Worker→Master 控制面切换

实现：

```text
Worker instance_id
RegisterWorker
WorkerProbe
WorkerRegistrationService 全局注册串行器
Heartbeat
ReportPlugins
single in-flight report
dirty coalescing
stale instance reject
```

`Worker instance_id/RegisterWorker` 的 fencing 雏形在基线已经存在；R06 复用它并增加 WorkerProbe、Heartbeat、
注册串行器和新报告模型。

`ReportWorkerSnapshot → ReportPlugins` 是协议替换和字段删除，不是兼容性加字段。新协议不再上报：

```text
revision / accepted_revision
active_tasks
max_tasks
capabilities
model_info_json
process_id / rpc_endpoint
```

capacity 改由 RegisterWorker/WorkerProbe 建立，active 改由 Master Reservation 维护，Plugin 报告只携带完整逻辑能力集合。
因此 R06 必须在同一阶段完成 Master 新 consumer 与 Worker 新 provider，再切流量；旧 snapshot provider/consumer 在切换验证
通过前同时保留，不允许出现一端先删字段、另一端仍读取的中间提交。

R06～R09 是明确的源码迁移窗口：Worker 同时发送新 `ReportPlugins` 和旧 `ReportWorkerSnapshot`。Master 的新路由、
instance fencing 和 capacity 只读取新控制面；旧 Snapshot 仅维护 `/algorithms`、`/models` 的 legacy discovery projection，
不得再反向覆盖新 WorkerSlot、active 或 PluginKey 集合。旧发现 HTTP、旧 Snapshot RPC、capabilities 和
`model_info_json` 在 R10 同时删除，避免 R06～R09 出现接口仍注册但数据已经中断的状态。

必须测试：

```text
old Worker ReportPlugins after new instance
→ rejected

delayed old RegisterWorker after new instance
→ WorkerProbe mismatch
→ must not replace new slot
```

---

# 71. R07 — Master WorkerReservation / 同步执行切换

Master 新增：

```text
WorkerSlot
WorkerReservationResult
WorkerReservation
WorkerClient::Calculate
JobService::Run
```

其中 `NotFound/Unavailable` 区分、同步 `JobService::Calculate` 和 Master→Worker Calculate 调用在基线已存在。
R07 的真实新增是原子 `ReserveWorker()`、RAII release 和 v2 Client seam；`JobService::Run` 从现有同步 Calculate 逻辑提取，
不得并行保留两套业务执行实现。

先切：

```text
sync Calculate HTTP 路径
```

到新链：

```text
JobService::Run
→ ReserveWorker
→ Worker.Calculate
```

async 暂时仍可使用旧实现。

本阶段旧：

```text
StartTask/GetTask
JobEvent
```

仍不能删除。

---

# 72. R08 — Async JobExecutor 切换

实现：

```text
有界 JobExecutor
TrySubmit
Stop
queue full
JobRegistry retention
```

R08 明确接受以下行为变化：

```text
删除旧 StartTask kIndeterminate reconcile/重试语义
每个已受理 Job 只调用一次 Worker.Calculate，不透明换 Worker、不自动重试
队列满发生在受理前 → HTTP 503 且不留 Pending
HTTP 200 后后台 transport failure → Job Failed，由 query 观察
```

该变化必须由专项 characterization/迁移测试证明，不能以“实现细节删除”带过。

async 切：

```text
Submit
→ JobExecutor
→ JobService::Run
→ Worker.Calculate
```

至此：

```text
sync
async
```

都使用新执行链。

此时才能确认：

```text
Worker StartTask/GetTask
Plugin Start/GetExecution
JobEvent
```

已经没有生产消费者。

---

# 73. R09 — 删除旧执行协议与状态机

删除：

```text
Worker StartTask
Worker GetTask
Worker Task state store
ReportJobEvent

Plugin StartExecution
Plugin GetExecution
ExecutionState
Execution store
Lease
RenewLease
UnregisterPlugin
HealthCheck
Handshake
旧 WorkerPlugin execution Proto
旧 MasterWorker task Proto
```

R09 暂时保留经过裁剪的 legacy Snapshot RPC/Proto 及其双报 adapter，只服务尚未删除的 `/algorithms`、`/models`；
不得保留旧 JobEvent 或旧执行类型依赖。该临时兼容面在 R10 与旧发现 HTTP 一起删除。

保留新协议。

本阶段必须全量：

```text
Debug
Release
Standalone
Distributed
```

回归。

---

# 74. R10 — HTTP 切 cpp-httplib

因为 R00 已经存在 characterization tests：

```text
cpp-httplib HttpServer
```

除了已授权删除的 `/api/dcp/v1/algorithms` 和 `/api/dcp/v1/models` 外，只需要复现现有 HTTP
contract。

保留：

```text
job_id
legacy
现有 status/query 行为
```

复现基线已有 route-key URL，扩展 subtype 路径，并新增 `GET /api/dcp/v1/plugins`。

删除：

```text
GET /api/dcp/v1/algorithms
GET /api/dcp/v1/models
ListAlgorithms
ListModels
AlgorithmInfo HTTP 展示投影
ModelInfo HTTP 展示投影
WorkerService::ListAlgorithms
WorkerService::ListModels
AlgorithmAvailability
ModelDescriptor
capabilities 汇总链路
model_info_json 上报与传递链路
ReportWorkerSnapshot
legacy Snapshot 双报 adapter/projection
旧 MasterWorker control Proto
master_http.proto
brpc HTTP Service
```

前提：

```text
新 httplib E2E 与旧 characterization 全通过
```

---

# 75. R11 — RuntimeDb / dcpctl / sqlite3 CLI

切换：

```text
RuntimeDb 新 logical capability projection
dcpctl status plugins 新语义
packaged sqlite3 CLI
```

删除：

```text
Python sqlite3 status path
Plugin PID/endpoint runtime projection字段
```

保证 RuntimeDb 写失败不影响执行链。

---

# 76. R12 — Feature Enable / Cleanup / 发布

最后才启用：

```text
subtype 非空
duplicate id across PluginKey
```

同时：

```text
升级 package baseline data
安装/升级/卸载全链
systemd/pidfile/dcpctl 复合键
```

执行旧符号扫描。

---

# 77. 阶段门禁

每阶段：

```text
修改
↓
对本阶段修改的 C++ 执行 clang-format（无 C++ 变更则 N/A）
↓
./scripts/build.sh debug
↓
执行阶段专项测试
↓
./scripts/run_tests.sh（全部既有测试）
↓
确认无新增编译警告；已知可接受警告必须记录评估
↓
commit
```

不得以直接调用零散 CMake target 代替上述项目入口。CMakeLists.txt 或目录结构变化时，同时核对并按需更新
`scripts/build.sh`、`scripts/run_tests.sh`。

关键 seam 阶段：

```text
R00
R01
R04
R06
R09
R10
R12
```

额外：

```text
./scripts/build.sh release
./scripts/run_tests.sh
```

任何阶段禁止提交：

```text
“当前编译不过，下一阶段会修”
```

---

# 78. Plugin ABA 必测场景

必须新增：

```text
旧 runtime A instance=I1 endpoint=X

Calculate A1 在途
Calculate A2 在途

A1 transport fail
→ Remove(X,I1)

新 runtime B:
endpoint=X
instance=I2
→ Register/Probe
→ current=(X,I2)

旧 A2 transport fail
→ Remove(X,I1)
→ 必须 no-op

最终：
(X,I2) 仍存在
```

等价 runtime：

```text
Worker 选中 A=(X,I1)
↓
endpoint X 被同 PluginKey 的 B=(X,I2) 复用
↓
Calculate(data) 到达 B
→ 允许正常执行

endpoint X 尝试注册为不同 PluginKey
→ endpoint owner mismatch
→ 拒绝注册
```

注册串行化：

```text
I1 Register 延迟
I2 Register 先进入串行器并提交
I1 随后进入
→ Probe 返回 I2
→ I1 注册失败
→ Directory 仍为 I2
```

---

# 79. stale heartbeat 必测

```text
A=(X,I1)
↓
B=(X,I2) 替换

旧 A heartbeat(X,I1)
↓
registered=false
且
不得刷新 B.lastHeartbeat
```

---

# 80. Worker instance 必测

```text
Worker A:
endpoint=W
instance=I1

Report old-set 在途

Worker B:
endpoint=W
instance=I2
Register
Report new-set

旧 I1 报告到达
→ 必须拒绝
→ new-set 不变
```

还必须验证：

```text
旧 RegisterWorker(I1) 延迟到新 I2 注册之后
→ WorkerProbe 返回 I2
→ 不得用 I1 覆盖新 slot
```

---

# 81. Reserve 必测

```text
route 不存在
→ NotFound

route 有 Worker，但全部 active==capacity
→ Unavailable

route 有可用 slot
→ Ok + Reservation

并发 N 次 Reserve
→ active 永不超过 capacity

old instance Reservation
+ new Worker instance replacement
→ old reservation 只减 old slot
```

---

# 82. JobExecutor 必测

```text
queue 未满 Submit
→ accepted

queue 满
→ 503
→ 无永久 Pending

HTTP 200 后后台 Worker transport failure
→ Job Failed
→ 原 HTTP 响应不变
→ 不重试 Worker.Calculate

旧 kIndeterminate/reconcile characterization
→ R08 前证明旧行为
→ R08 后证明生产链无旧重试消费者

Stop with queued jobs
→ queued → Failed

Stop with running
→ 等 RPC deadline

terminal result budget
→ 清最旧终态
```

---

# 83. HTTP characterization 必测

R00 必须锁定当前：

```text
所有 path
method
request fields
response fields
job_id
status
result
error body
Content-Type
HTTP status
legacy behavior
```

特别检查：

```text
jobs/calculate
jobs/status/query
```

V3 新 HttpServer 必须通过这些 golden tests。

两个旧能力发现接口不是兼容 golden contract。R10 必须验证：

```text
GET /api/dcp/v1/algorithms
→ 404
GET /api/dcp/v1/models
→ 404
不存在 ListAlgorithms / ListModels / capabilities / model_info_json 生产代码残留
```

统一 Plugin 发现接口必须验证：

```text
GET /api/dcp/v1/plugins
只返回 type/subtype/id/name/route_key
同一 PluginKey 去重
稳定排序
route_key 由统一 MakeRouteKey 生成
```

---

# 84. Schema v5 必测

```text
v4 → v5
user_version=5
旧记录 subtype=""
id 原值保留
type 原值保留
name/version/enabled 原值保留

same id:
model/acoustic/12
model/route/12
→ 可共存

same exact PluginKey
→ 冲突

invalid subtype
→ DB reject

migration failure
→ 原 v4 不变

rollback
→ v4 backup 可恢复
```

---

# 85. RuntimeDb / dcpctl 必测

```text
ready lifecycle
owner PID stale
Worker online/offline
logical Plugin AVAILABLE
Worker offline 删除能力投影
DB 写失败隔离
packaged sqlite3 read-only
no Python sqlite3 dependency
table/json output
```

---

# 86. 最终删除清单

最终生产代码不得存在：

```text
OperationStatus
OperationCode
PluginDescriptor

JobResult proto
JobState proto

Worker Task lifecycle
TaskState
StartTask
GetTask
ReportJobEvent

Plugin Execution lifecycle
ExecutionState
StartExecution
GetExecution

Lease
RenewLease
HealthCheck
Handshake
protocol_version
contract_digest

Plugin process_id

Worker Snapshot
snapshot revision
accepted_revision
master_epoch

master_http.proto
brpc HTTP protobuf shell

Python sqlite3 dcpctl query
```

---

# 87. 最终明确保留

```text
Plugin instance_id
    仅 Worker↔Plugin runtime fencing

Worker instance_id
    仅 Worker→Master instance fencing

WorkerReservation
    原子 capacity reservation

WorkerRouteSelectionStatus
    kReady / kNotFound / kUnavailable

Calculate
    success + data + message

JobState
    Master C++ only

RuntimeDb
    ops projection only
```

---

# 88. 最终明确不增加

```text
CalculateCode
RegisterPluginDisposition
通用 Response/Status
Plugin generation
Lease token
master_epoch
Plugin PID 上报
Plugin endpoint 上报 Master
Job persistence
多 Master HA
自动 Worker retry
```

---

# 89. V3 目标主要目录

不进行无关目录再造。

```text
src/
├── common/
│   └── Protocol/
│
├── master/
│   ├── App/
│   ├── Http/
│   ├── Job/
│   ├── Worker/
│   └── Runtime/
│
├── worker/
│   ├── App/
│   ├── Master/
│   ├── Plugin/
│   └── Task/
│
├── plugins/
│   ├── Core/
│   ├── Identity/
│   ├── Model/
│   └── Host/
│
└── standalone/
```

禁止为了本轮新增：

```text
Infrastructure/
Repository/
AdapterFactory/
NetworkManager/
RuntimeManager/
```

等没有真实消费者的抽象。

---

# 90. V3 核心解决逻辑总览

本节与 §92 只提供摘要，§93 只提供 R00～R12 索引。发生表述差异时，以 §2.4 基线矩阵、§3～§89 详细合同和
§91 Definition of Done 为准；修改详细合同后必须同步检查三处摘要，避免重复描述漂移成第二份权威。

## 90.1 阶段断链

问题：

```text
Provider 先删旧 API
Consumer 后迁移
```

方案：

```text
Add → Switch → Delete
```

收益：

```text
每阶段可编译
每阶段可回归
问题定位局部化
```

---

## 90.2 Plugin ABA

问题：

```text
旧在途操作可能修改新 endpoint runtime
```

方案：

```text
endpoint + instance_id 条件 Touch/Remove
```

为什么不用隔离期：

```text
隔离期 + RPC 计数 + 最大延迟
更复杂
```

为什么不是旧 instance framework：

```text
instance_id 只有 stale fencing 一个消费者
```

---

## 90.3 Worker capacity

问题：

```text
Select 和 active++ 分开
会 oversubscribe
现有状态已区分 404/503，但选择不是容量预留
```

方案：

```text
WorkerRouteSelectionStatus
+
atomic ReserveWorker()
+
RAII Reservation
```

其中状态分类复用基线语义；新增价值是原子预留和只释放所捕获旧 slot 的生命周期保证，不是枚举改名。

为什么这里有 enum：

```text
Master 确实有不同控制流消费者
```

---

## 90.4 Calculate 错误

问题：

```text
是否要增加 CalculateCode
```

方案：

```text
不加
保持 success + data + message
```

为什么：

```text
当前下游业务失败对 Master 都是 Job Failed
没有不同控制流消费者
```

---

## 90.5 HTTP

问题：

```text
重构时误改已有外部字段
```

方案：

```text
R00 characterization
→ cpp-httplib 复现
```

为什么：

```text
内部重构不等于 API redesign
```

---

## 90.6 Schema

问题：

```text
复合身份必须早于运行链支持
但旧 RPC 不能表达 subtype
```

方案：

```text
先升级 Schema capability
暂不 enable 新数据
最终链路完成后 feature enable
```

为什么：

```text
数据库能力和业务能力分离 rollout
```

---

## 90.7 RuntimeDb

问题：

```text
旧 dcpctl 依赖 PID/endpoint
但新 Master 不应该知道这些
```

方案：

```text
改变 dcpctl status plugins 语义为逻辑能力
```

为什么：

```text
运维不能倒逼业务协议携带无业务消费者字段
```

---

# 91. V3 Definition of Done

只有满足以下条件，整改完成：

```text
Debug full PASS
Release full PASS

Standalone E2E PASS
Distributed E2E PASS

HTTP characterization PASS
legacy discovery endpoints removal PASS
Plugin discovery PASS
route-key HTTP subtype extension PASS
legacy HTTP PASS

Plugin ABA tests PASS
Plugin registration serialization tests PASS
Plugin endpoint owner invariant tests PASS
Worker instance stale report tests PASS
Worker registration verification tests PASS
Reserve concurrency tests PASS
JobExecutor resource tests PASS

plugin.db v4→v5 migration PASS
upgrade/rollback PASS
same id different PluginKey PASS

package/install/uninstall PASS
offline build PASS

dcpctl packaged sqlite3 PASS

旧协议/状态机残留扫描 PASS
```

---

# 92. 最终架构摘要

```text
Plugin identity
    = type/subtype/id

Plugin runtime
    = endpoint

Plugin runtime fencing
    = instance_id
    = Worker-local only

Worker runtime
    = endpoint + instance_id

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
    = WorkerRouteSelectionStatus
    + atomic ReserveWorker
    + WorkerReservation

Liveness
    = Heartbeat

Plugin validation
    = Probe

Plugin capability report
    = full-set, event-triggered, single in-flight

plugin.db
    = PRIMARY KEY(type, subtype, id)

RuntimeDb
    = ops projection only

dcpctl
    = Bash + packaged sqlite3
    = logical capability observation
```

---

# 93. 实施起点

V3 冻结后，不直接从“删旧 Proto”开始。

正式顺序：

```text
R00  合同冻结
R01  Identity / DB / Deploy capability
R02  New Proto add-only
R03  Plugin v2 Provider adapter（复用现有同步执行）
R04  Worker→Plugin control switch
R05  Worker v2 Calculate adapter（复用现有 TaskService/PluginClient）
R06  Worker→Master control switch
R07  Master atomic reservation + v2 sync switch
R08  Master async switch（显式删除旧 reconcile 语义）
R09  Delete old execution protocols
R10  cpp-httplib HTTP switch
R11  RuntimeDb / dcpctl
R12  Feature enable / final cleanup / release
```

> **V3 最核心的实施原则：任何旧 seam 的删除，必须发生在新 seam 已建立、所有生产消费者已切换并通过回归之后。**

> **V3 最核心的设计原则：只为真实正确性问题增加最小状态；只为真实控制流差异增加结构化结果；不因为“看起来完整”恢复已删除的复杂协议体系。**
