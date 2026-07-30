# DCP 架构整改实施方案

> **版本**：v2.1  
> **设计依据**：《DCP 完整架构设计方案 v3.1》  
> **计划性质**：对账驱动、差异实施、双轨发布。  
> **核心原则**：不重新规划已经完成的重构；不为旧 Model route 和 Host `-1` 建兼容层；当前迭代保留旧 HTTP envelope，后续按门禁移除；managed Plugin 作为独立功能轨。

---

# 0. 实施总览

实施不再采用原来的严格：

```text
P00 → P01 → ... → P14
```

改为：

```text
P-1 历史成果对账
    ↓
C0 兼容合同冻结
    ↓
P00 当前基线与安全网
    ↓
Track R：核心结构整改
    └─────────────┐
                  └→ Track S：managed Plugin 独立功能
```

## 0.1 Track R：核心重构

```text
R01 物理结构差异迁移
R02 Common/UUID
R03 Plugin 身份差异整改
R04 Worker Plugin 子组件
R05 PluginManager
R06 Worker Task / 删除 WorkerComponent
R07 ExecutionScheduler + ExecutionStore
R08 RuntimeService 合并
R09 App/Config 差异整改
R10 Master 收尾
R11 Namespace/CMake
R12 发布、升级和核心验收
```

## 0.3 文档可执行层级

本文件是 Phase 框架和强制规则，不是对账后的最终工单清单。

真正可开工的逐任务工单必须由 P-1/P00 产出：

```text
docs/refactor/scope-baseline.md
docs/refactor/progress.md
docs/refactor/phase/<phase>.md
```

每个 R 阶段文件必须补齐：

```text
真实文件清单
file:line 证据
提交粒度
单元/集成测试场景
风险
回滚点
验收命令
```

未生成上述产物时，只允许执行文档归档、P-1 和 P00，不允许直接按 R04/R06/R07 的概要开工。

## 0.2 Track S：managed Plugin

```text
S00 ADR 和需求边界
S01 进程原语
S02 Supervisor 状态机
S03 Worker 集成
S04 CLI/部署
S05 故障恢复和发布
```

Track S 可以在 R05 后开始原型，但正式集成依赖 R08 的 Runtime 关闭语义稳定。

核心重构 Release R 不依赖 Track S 完成。

---

# -1. 文档权威清理（开工前立即完成）

这是零代码风险任务，应在 P-1 前完成。

## -1.1 建立权威索引

创建：

```text
docs/refactor/historical-plans.md
```

初始状态：

```text
DCP完整架构设计方案_v3.1.md       ACTIVE
DCP架构整改实施方案_v2.1.md       ACTIVE
v3.0 / v2.0                       SUPERSEDED
v2.1 / v1.1                       REFERENCE_ONLY
更早版本                           ARCHIVED
```

## -1.2 归档旧文档

二选一：

```text
在旧文档文件头增加 SUPERSEDED 标记和新文档链接
或移动至 docs/refactor/archive/
```

禁止保留没有权威状态的多套可执行计划。

---

# 1. P-1：历史成果对账与范围剪裁

## 1.1 目标

确认：

```text
哪些目标已经完成
哪些只完成一部分
哪些从未合入
哪些已经回退
哪些被后续方案替代
```

没有完成 P-1，不得创建后续实际开发任务。

## 1.2 输入

```text
.planning/*
docs/*重构*.md
docs/*整改*.md
docs/*执行方案*.md
Git log
Git branch
当前 src/
当前 test/
当前 CMakeLists.txt
当前 resources/
当前 scripts/
当前 packaging/
```

## 1.3 任务

### P-1-01：冻结当前 Git 基线

记录：

```text
branch
HEAD commit
工作区状态
source tree hash
VERSION
release notes 版本
编译器和 Conan profile
```

预期分支若为 `2.1.1`，必须由实际 Git 命令确认，不能用归档名代替。

### P-1-02：登记全部历史方案

生成：

```text
docs/refactor/historical-plans.md
```

每份文档记录：

```text
文档名称
目标范围
关联提交
当前状态
权威关系
```

状态：

```text
ACTIVE
PARTIALLY_MERGED
SUPERSEDED
REVERTED
REFERENCE_ONLY
```

### P-1-03：对账 Master 重构

重点核对：

```text
WorkerClient
WorkerDirectory
WorkerExecutionPort
WorkerRouter
WorkerSession
WorkerSessionInvalidator
WorkerChannelPool
ModelIndex
PluginAvailabilityView
HttpGateway 命名
Application 空层
```

根据当前审查的预期：

```text
多数 Worker 组件可能已完成
WorkerChannelPool 可能仍待归位
Application/Model 和 Application/Plugin 可能仍待收尾
MasterHttpGateway 可能仍待改名
```

必须以当前分支代码为准。

### P-1-04：对账 Model 身份历史

核对历史提交和当前代码：

```text
Model plugin_id
算法名归一化
metadata_digest
route 生成
ModelRegistry
发布接口
```

尤其核对审查中提到的提交是否仍在当前分支。

### P-1-05：对账 Worker/Plugin 历史

核对：

```text
WorkerComponent
ExecutionCapacity/TaskCapacity
worker/Runtime/
worker/Service/
PluginRegistry
PluginRuntimeDirectory
PluginChannelPool
PluginMetadataStore
PluginRegService
```

不得假定存在 `worker/Execution/`；目录和文件迁移目标必须根据当前代码逐项生成。

### P-1-06：定性 `scheduler.proto`

通过以下证据判断：

```text
CMake/ProtoGeneration 是否生成
是否被其他 proto import
是否存在 service/client 实现
是否有运行时调用
是否仅剩历史文件
```

结论只能是：

```text
ACTIVE
PARTIAL
ZOMBIE
```

只有 `ZOMBIE` 才能进入删除任务。

### P-1-07：对账 Config 历史

逐个确认：

```text
MasterConfig
WorkerConfig
StandaloneConfig
ModelHostConfig
PluginHostConfig
```

状态必须是：

```text
DONE / PARTIAL / NOT_STARTED / REVERTED
```

### P-1-08：强制代码证据格式

每条结论必须附至少一种当前代码证据：

```text
file:line
rg 命令及结果
CMake target/source 列表
Proto 生成依赖
Git commit + diff
可执行测试结果
```

禁止仅引用：

```text
旧 progress.md
历史方案中的 complete 标记
记忆或口头结论
```

`DONE` 至少需要当前文件证据和回归测试证据；无法证明时只能标记 `PARTIAL` 或 `UNKNOWN`，并创建核实任务。

### P-1-09：生成范围基线

输出：

```text
docs/refactor/reconciliation.md
docs/refactor/scope-baseline.md
```

表格：

| 目标 | 历史方案 | 提交 | 当前代码证据 | 状态 | 保留任务 |
|---|---|---|---|---|---|

### P-1-10：剪裁后续计划

规则：

```text
DONE           → 删除对应开发任务，只保留回归验证
PARTIAL        → 只保留差异
REVERTED       → 记录回退原因后重新设计
SUPERSEDED     → 不再实施旧方案
NOT_STARTED    → 保留完整任务
```

## 1.4 退出条件

```text
所有历史方案已登记
所有关键目标有当前代码证据
R03/R09/R10 已按差异重写
不存在“整理已有类”这种无明确差异任务
```

---

# 2. C0：兼容合同冻结

## 2.1 旧 HTTP envelope

决策：

```text
当前迭代保留
后续迭代按门禁移除
```

### C0-01：固定当前兼容合同

输入：

```json
{
  "id": 7,
  "input_payload": {}
}
```

明确：

```text
id 解释为当前有效 Model plugin_id
input_payload 归一化为内部输入
当前迭代不得拒绝该格式
```

不保证：

```text
旧 Model route
旧 ID 推导规则
废弃 ID alias
```

### C0-02：固定边界

旧格式只允许存在于：

```text
master/Gateway/HttpGateway
master HTTP 测试
兼容接口文档
兼容调用指标
```

禁止在以下模块出现旧 envelope 字段：

```text
JobManager
WorkerRouter
Worker
Plugin
```

### C0-03：当前迭代兼容测试与观测

至少覆盖：

```text
旧 envelope 同步请求
旧 envelope 异步请求
旧 id 存在
旧 id 不存在
input_payload 缺失
类型错误
与新格式结果一致
deprecated 日志或指标产生
```

### C0-04：定义后续下线门禁

旧 envelope 仅可在后续独立迭代删除，且必须满足：

```text
已知外部调用方清单完整
所有调用方完成新格式迁移
旧格式调用有可靠指标
连续约定窗口旧调用量为 0
发布说明提前公告
新格式系统测试通过
回滚包可用
业务 Owner 和架构负责人批准
```

当前整改计划只建立观测和下线条件，不执行删除。

## 2.2 旧 Model 身份和 route

决策：

```text
不兼容
```

### C0-05：定义 Model 身份切换合同

目标：

```text
plugin_id 来自当前 plugin.db
route = model/<plugin_id>
```

明确不实现：

```text
旧 route alias
旧 ID 双读
旧 route fallback
```

### C0-06：Model 迁移前置清单

上线前必须完成：

```text
plugin.db 数据迁移
Model 包身份字段核对
内部配置更新
测试数据更新
部署清单更新
所有内部 producer 使用新 route
收集全部外部实际调用的 Model id
逐项确认迁移后 id 仍指向预期 Model
为每个外部 id 核对项记录 Owner 和证据
```

旧 HTTP envelope 无需修改，只要其 `id` 是当前有效 Model plugin_id。

### C0-07：Model 失败和回滚

切换后旧 Model route 返回明确错误。

回滚方式：

```text
回滚整个二进制和 plugin.db 备份
```

不通过保留双轨代码回滚。

## 2.3 Host `plugin_id=-1`

决策：

```text
不兼容
```

### C0-08：定义 Host 拒绝合同

以下请求必须失败：

```text
plugin_id <= 0
Host 无 plugin.db 记录
route != host/<plugin_id>
model_info 为空推断 Host
```

### C0-09：Host 迁移前置清单

```text
为所有 Host 建立正数 plugin_id
更新 plugin_data.sql
更新 Host 包/配置
更新注册测试
更新部署样例
```

### C0-10：Host 回滚

同样采用：

```text
二进制 + plugin.db 整体回滚
```

不保留 `-1` 兼容路径。

## 2.4 退出条件

```text
当前迭代 HTTP 兼容边界、测试和观测已冻结
后续下线门禁已定义，但当前计划不删除旧格式
所有外部可调用 Model id 已完成迁移有效性核对
Model 新身份迁移清单完整
Host 正数身份迁移清单完整
```

---

# 3. P00：当前基线与安全网

P00 只针对 P-1 确认的真实剩余工作建立测试。

## 3.1 构建基线

记录：

```text
Debug
Release
Sanitizer 可用性
测试总数
已知失败
安装包构建
```

## 3.2 必须补齐的行为测试

### P00-01：HTTP 当前迭代兼容测试

按 C0 执行。

### P00-02：Plugin 注册测试

覆盖：

```text
Model 正数 ID
Host 正数 ID 目标行为
Host -1 当前行为基线
route
descriptor
Handshake
租约
注销
```

若当前代码仍接受 `-1`，测试先记录当前事实；R03 修改时切换预期。

### P00-03：Worker Task 测试

```text
同步
异步
容量
Plugin 不可用
Job 事件
```

### P00-04：ExecutionStore 当前行为

锁定：

```text
线程
队列
状态
TTL
关闭
```

### P00-05：ModelHost/PluginHost Service

固定两套 Service 行为差异，为 R08 合并做准备。

### P00-06：dcp-model-ctl 当前行为

覆盖：

```text
start
stop
restart
status
日志解析 instance_id
锁
```

这些测试在 Track S 替换后更新。

## 3.3 退出条件

```text
所有高风险路径有测试
已知失败有记录
P-1 剪裁后的任务均有保护测试
```

---

# 4. R01：物理结构差异迁移

只迁移 P-1 确认仍未完成的目录和无争议名称，不改行为。

候选任务：

```text
ModelHost/ → Model/
已有共享 Execution/Registration → plugins/Core/
worker/PluginManager/ → worker/Plugin/
master/Proto → master/Protocol
MasterHttp.proto → master_http.proto
MasterHttpGateway → HttpGateway
```

每个任务必须先检查是否已经完成。

## 4.1 提交原则

```text
一次只移动一个模块
更新 CMake/include/test/install
不同时改 namespace
不同时改业务逻辑
```

## 4.2 验收

```text
行为测试不变
旧路径无引用
Git rename 可追踪
```

---

# 5. R02：Common 与 UUID

## 5.1 任务

```text
引入 stduuid
建立 common/Identity/Uuid.*
建立 dcp_identity + dcp::identity
迁移 UUID 调用
删除 common/Base
```

第三方头文件只出现在 `Uuid.cpp`。

## 5.2 测试

```text
格式
合法/非法
版本位
并发生成
旧格式兼容
```

## 5.3 退出

```text
common/Base 不存在
业务模块不 include stduuid
```

---

# 6. R03：Plugin 身份差异整改

该 Phase 必须使用 P-1 结果，不从零重做 Model。

## 6.1 R03-A：Model 现状确认和补差

只处理标记为 `PARTIAL` 或 `NOT_STARTED` 的内容：

```text
正数 plugin_id
model/<plugin_id>
ModelRegistry
metadata_digest
PluginDescriptor
```

已经完成的 Model 逻辑只加回归测试，不重写。

## 6.2 R03-B：Host 正式身份

### R03-B01：Schema

冻结：

```text
plugin_info.type ∈ {model, host}
plugin_id > 0
UNIQUE(type, name, version)
PRAGMA user_version
```

### R03-B02：Host 数据

```text
plugin_data.sql 增加 Host 正数记录
已有 plugin.db migration
备份和幂等升级
```

### R03-B03：HostRegistry / HostIdentity

负责：

```text
查询权威身份
enabled
type=host
version
route=host/<plugin_id>
```

### R03-B04：删除 `-1`

直接删除：

```text
plugin_id=-1
model_info.empty() 推断 Host
```

不增加兼容分支。

## 6.3 R03-C：协议收敛

```text
PluginType
PluginDescriptor
ModelDescriptor
HostDescriptor
route 生成
注册静态校验
```

## 6.4 R03-D：有界 Handshake

```text
静态校验
锁外临时 Channel
3 秒默认超时由 RegistrationOptions 唯一定义
成功后提交 Directory
失败返回 UNAVAILABLE
```

## 6.5 验收

```text
Model/Host ID 全为正数
无旧 Model route fallback
无 Host -1 分支
当前迭代旧 HTTP envelope 仍通过
```

---

# 7. R04：Worker Plugin 子组件拆分

目标：

```text
Registration
Directory
Client
Health
Store
Snapshot
```

## 7.1 任务

### R04-01 `PluginRuntimeStore`

只负责 `plugin_runtime.db` 诊断投影。

### R04-02 Store 失败策略

确定：

```text
Directory 是实时权威
Store 写失败不破坏实时注册
记录错误和指标
```

### R04-03 `PluginDirectory`

只负责实时索引、租约和副本选择。

### R04-04 capability 冲突

注册时明确拒绝，不依赖无序容器随机结果。

### R04-05 `PluginChannelPool`

只负责 Channel 缓存。

### R04-06 `PluginClient`

只调用已选定实例。

### R04-07 `PluginHealthMonitor`

只做健康循环和状态反馈。

### R04-08 `PluginSnapshotBuilder`

只从 Directory 生成快照。

### R04-09 `PluginRegistrationValidator`

集中静态校验。

### R04-10 `PluginRegistrationService`

只做协议适配和协调。

## 7.2 验收

```text
Directory 不拥有 Channel/SQLite/线程
Client 不选择实例
Store 不参与路由
Snapshot 不反查 SQLite
```

---

# 8. R05：PluginManager

## 8.1 任务

```text
定义最小接口
接管子组件所有权
实现启动失败回滚
实现统一调用流程
替换 Worker 内部直接依赖
增加生命周期集成测试
```

推荐接口：

```cpp
class PluginManager
{
public:
    bool Start();
    void Stop();

    PluginRegistrationService& RegistrationService();

    PluginCallResult Execute(
        std::string_view routeKey,
        const PluginCallRequest& request);

    PluginSnapshot BuildSnapshot() const;
};
```

## 8.2 禁止

`PluginManager.cpp` 不得包含：

```text
SQL
route map 实现
brpc Channel 细节
健康线程循环
fork/exec
```

## 8.3 退出

```text
Worker Plugin 只有一个管理入口
Manager 只是装配和协调
```

---

# 9. R06：Worker Task 与 WorkerComponent 删除

## 9.1 目标

```text
worker/Task/
├── TaskService
├── TaskExecutor
├── TaskCoordinator
└── TaskCapacity
```

## 9.2 任务

```text
ExecutionCapacity → TaskCapacity
固定 TaskCoordinator 边界
提取 TaskExecutor
WorkerExecutionServiceImpl → TaskService
WorkerApp 接管装配
迁移同步路径
迁移异步路径
迁移快照和负载
删除 WorkerComponent
迁移并删除 worker/Service
迁移并删除 worker/Runtime（实际文件去向由 P-1 结果确定）
```

## 9.3 验收

```bash
rg "WorkerComponent" src test
```

必须无结果。

边界：

```text
TaskService 无业务状态
TaskExecutor 无 Channel/route map
PluginManager 无 Task 状态
```

---

# 10. R07：ExecutionScheduler + ExecutionStore

## 10.1 固定语义

```text
reserved
queued
running
terminal
```

```text
in_flight = reserved + queued + running
terminal 不占容量
```

## 10.2 任务

### R07-01 `ExecutionOptions`

唯一默认值：

```text
kDefaultMaxConcurrency
kDefaultMaxQueueSize
```

### R07-02 `ExecutionTypes`

```text
ExecState
SubmitResult
ExecResult
ExecutionRecord
```

不得使用 protobuf 作为 Core 内部类型。

### R07-03 `ExecutionScheduler`

```text
TryReserve
FIFO
并发限制
排队限制
StopAccepting
CancelPending
WaitRunning
Shutdown
```

### R07-04 `AdmissionTicket`

流程：

```text
TryReserve
Store::CreatePending
Existing/Conflict → Ticket 释放
成功 → Commit
运行 → MarkRunning
完成 → Complete/Fail
```

### R07-05 同步路径

同步也必须经过 Ticket/Scheduler。

### R07-06 关闭方案 B

```text
拒绝新请求
取消 queued
等待 running
terminal 保留 TTL
```

### R07-07 删除重复容量

ModelRuntime/HostRuntime 不得再拥有宿主级线程池或计数。

## 10.3 确定性测试

```text
running 上界
queued 上界
reserved+queued+running 上界
terminal 不影响准入
容量满的下一个立即失败
FIFO
同步异步共享
Ticket 未 Commit 自动释放
Stopping 后拒绝
Shutdown 等待未决 Ticket
```

---

# 11. R08：RuntimeService 合并

## 11.1 任务

```text
建立旧 Service 差异表
定义 PluginExecutor
ModelRuntime 实现
HostRuntime 实现
提取 ResultJson
实现 RuntimeService
ModelHost 接入
PluginHost 接入
删除旧 Service
```

## 11.2 验收

```bash
rg "ModelHostService|PluginHostService" src test
```

无结果。

同一参数化测试覆盖 Model 和 Host：

```text
同步
异步
查询
健康
无效 JSON
容量满
Stopping
异常
```

---

# 12. R09：App/Config 差异整改

R09 范围由 P-1 确认，不假定历史配置工作未完成。

## 12.1 子阶段

### R09-A：现有 App/Config

可独立完成：

```text
MasterApp/Config
WorkerApp/Config
StandaloneApp/Config
ModelHostApp/Config
PluginHostApp/Config
薄 Main
```

### R09-B：Execution 配置

依赖 R07：

```text
max_concurrency
max_queue_size
```

默认引用 `ExecutionOptions`。

### R09-C：managed 配置

属于 Track S，不阻塞 R09-A/R09-B 发布。

## 12.2 验收

```text
Main 无业务逻辑
App 无 YAML 解析
配置可单测
启动失败可回滚
```

---

# 13. R10：Master 收尾

基于当前审查，预计只保留少量收尾；P-1 后确认最终任务。

候选：

```text
Application/Model/ModelIndex 收敛
Application/Plugin/PluginAvailabilityView 收敛
WorkerChannelPool 移入 master/Worker
MasterHttpGateway → HttpGateway
清理空 Application/Scheduler 层
更新 CMake 和文档
```

不重新规划已经存在的：

```text
WorkerClient
WorkerDirectory
WorkerExecutionPort
WorkerRouter
WorkerSession
WorkerSessionInvalidator
```

除非 P-1 发现其当前实现仍有明确职责缺陷。

## 13.1 永久 HTTP 兼容验收

Master 收尾后仍必须通过：

```text
旧 envelope
新请求格式
相同内部 Job 语义
旧 id 解析当前 Model plugin_id
```

---

# 14. R11：Namespace 和 CMake

## 14.1 Namespace

```text
dcp::common
dcp::plugin
dcp::master
dcp::worker
dcp::standalone
```

按一级模块独立提交。

## 14.2 Targets

实体 snake_case，建立 `dcp::` ALIAS。

## 14.3 依赖检查

```text
禁止 include 路径
target 依赖图
循环依赖检测
PUBLIC/PRIVATE/INTERFACE 审查
```

---

# 15. R12：核心发布、升级和验收

## 15.1 数据迁移

```text
plugin.db 备份
schema migration
Host 正数 ID
升级幂等
整体回滚
```

不保留旧 Model route 或 Host -1 代码。

## 15.2 脚本

在 Track S 未发布时：

```text
dcp-model-ctl 可继续作为 self-managed 外部工具
```

但必须修复安全和确定性问题：

```text
不依赖不稳定关联数组顺序
锁可靠
状态来源明确
```

日志解析彻底删除可在 Track S 替换 CLI 时完成。

## 15.3 核心验收

```text
旧 HTTP envelope 当前迭代可用
Model/Host 正数 ID
无旧 Model route fallback
无 Host -1
WorkerComponent 删除
Scheduler 容量正确
RuntimeService 统一
self-managed 模式完整运行
```

## 15.4 性能

采集：

```text
相同硬件和 Release 配置
预热 5 轮
至少 30 轮有效样本
保存原始数据和脚本
```

默认门槛：

```text
延迟退化 <= 10%
吞吐下降 <= 10%
RSS 增长 <= 15%
启动耗时退化 <= 15% 或绝对增加 <= 500ms
```

超限必须正式 waiver。

---

# 16. Track S：managed Plugin

## 16.1 S00：ADR 和需求边界

输出：

```text
ADR-001
managed/self-managed 行为
支持的平台
安装目录
权限模型
故障策略
```

同步规划：

```text
AGENTS.md
README.md
CLAUDE.md
部署文档
```

此阶段不改当前运行行为。

## 16.2 S01：进程原语

实现：

```text
PluginProcess
posix_spawn 或 fork/execve
waitpid
SIGTERM
SIGKILL
无 shell 拼接
无 std::system
```

单独测试：

```text
启动
退出码
信号
超时
无僵尸
无孤儿
```

## 16.3 S02：Supervisor 状态机

```text
Stopped
Starting
Running
Stopping
Backoff
Failed
```

实现：

```text
重启策略
指数退避
稳定后重置
结构化状态
```

不接入 Worker 业务。

## 16.4 S03：Worker 集成

前置：

```text
R05 PluginManager
R08 Runtime 关闭语义
```

启动顺序：

```text
注册服务可用
再启动 managed Plugin
```

停止顺序：

```text
Task 拒绝新请求
禁止自动重启
SIGTERM 子进程
保持注册服务用于注销
超时 SIGKILL
回收子进程
再关闭 Plugin 其他组件
```

## 16.5 S04：CLI 和部署

目标：

```text
dcpctl plugin list
dcpctl plugin start
dcpctl plugin stop
dcpctl plugin restart
dcpctl plugin status
```

旧 `dcp-model-ctl` 可作为兼容包装器。

删除：

```text
日志解析 instance_id
脚本 supervisor 循环
脚本 PID 权威
脚本直接查 SQLite
```

## 16.6 S05：发布验收

```text
managed Model
managed Host
self-managed 仍工作
崩溃退避
Worker 重启
端口冲突
优雅关闭
超时强杀
无孤儿/僵尸
文档同步
```

Release S 可独立于 Release R 发布。

---

# 17. Phase 管理规则

## 17.1 任务状态

```text
TODO
DOING
BLOCKED
DONE
CANCELED
```

## 17.2 完成定义

```text
代码
测试
CMake
安装
文档
旧代码删除
回滚说明
进度表
```

缺一不可。

## 17.3 提交规则

```text
一个提交一个主目标
任务 ID 与提交 ID 一一对应
目录迁移不混业务修改
协议修改不混 namespace
线程模型修改不混进程托管
```

---

# 18. 风险和回滚

| 风险 | 轨道 | 处理 | 回滚 |
|---|---|---|---|
| 历史成果被重复实现 | P-1 | 对账和剪裁 | 删除重复任务 |
| 旧 HTTP 被误删 | C0/R10 | 当前迭代合同测试 | 恢复 Gateway 兼容提交 |
| Model 身份迁移失败 | R03 | DB 备份和预检查 | 二进制+DB 整体回滚 |
| Host -1 切换失败 | R03 | 上线前清单 | 二进制+DB 整体回滚 |
| WorkerComponent 拆分遗漏 | R06 | 主链路测试和 `rg` | 回滚单个提取提交 |
| Scheduler 死锁 | R07 | TSan、确定性并发测试 | 回滚 R07 |
| Runtime 行为漂移 | R08 | 参数化对比测试 | 回滚 R08 |
| Supervisor 孤儿进程 | Track S | waitpid/故障注入 | 不发布 Release S |

---

# 19. 实际开工顺序

第一批只做：

```text
P-1-01 ～ P-1-10
C0-01 ～ C0-09
P00 安全网
```

完成后，重新生成：

```text
docs/refactor/progress.md
```

其中只包含 P-1 确认的真实剩余任务。

不得在对账前直接启动：

```text
R03
R06
R07
R08
Track S
```

---

# 20. 最终退出条件

## Release R

```text
历史方案已对账
当前迭代旧 HTTP envelope 兼容
旧格式调用具备 deprecated 指标
后续下线门禁已定义
旧 Model route 无兼容路径
Host -1 无兼容路径
WorkerComponent 删除
PluginManager 完成
Task/Execution 边界清晰
Scheduler/Store 分离
RuntimeService 统一
self-managed 模式完整
安装、升级、回滚通过
```

## Release S

```text
ADR-001 落地
managed/self-managed 均可用
脚本 supervisor 被正式能力替代
无孤儿和僵尸进程
项目约束文档同步
```
