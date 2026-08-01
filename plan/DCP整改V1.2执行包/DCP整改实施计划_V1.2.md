# DCP 整改实施计划 V1.2

> **唯一代码基线**：Git commit `0c750a0a8df9c8c832294c0e595e83dd1dfc5085`
> **Git 分支**：`2.1.1`
> **Git tree**：`ddc4a5a06521683ea6715e32ff89d2e35568d73d`
> **tracked files**：448
> **基线验证**：F00 必须在固定 commit 上重新执行 Debug/Release 构建与测试并记录
> **配套合同**：
>
> - `DCP目标源码结构与模块职责_V1.2.md`
> - `DCP数据结构与接口合同_V1.2.md`
> - `DCP文件变更白名单_V1.2.csv`
> - `阶段目录快照/F00.txt ... F12.txt`

---

# 1. 执行总规则

## 1.1 一次只执行一个阶段

阶段状态：

```text
TODO
DOING
BLOCKED
DONE
ACCEPTED
```

F00 直接从固定基线开始；F01–F12 只有在上一阶段 `ACCEPTED` 后才能开始。

## 1.2 每阶段开始前

```bash
git branch --show-current
git rev-parse HEAD
git status --short
```

必须满足：

```text
分支与 progress 记录一致
F00：HEAD 与固定基线一致
F01–F12：HEAD 与上一阶段验收记录提交一致
工作区干净
F01–F12 的上一阶段 ACCEPTED
```

满足上述条件后，将当前完整 HEAD 作为本阶段第一笔白名单内修改写入 progress 的 `Start HEAD`；后续不得改变该值。

## 1.3 文件限制

Agent 必须读取：

```text
DCP文件变更白名单_V1.2.csv
阶段目录快照/Fxx.txt
```

只允许执行：

```text
ADD
MODIFY
DELETE
MOVE
RENAME
```

不得：

```text
新增白名单外文件
自创目录
改变目标路径
保留 Legacy/New/V2 双轨
把私有实现重新公开成新模块
顺手修改相邻模块
```

## 1.4 设计冲突

遇到以下情况立即停止：

```text
需要修改白名单外文件
需要改变 Proto 字段号
需要改变公开接口职责
需要增加新依赖
需要改变目录结构
现有代码无法满足状态机合同
```

处理：

```text
阶段状态 → BLOCKED
记录证据和最小修改建议
不得提交绕过实现
```

## 1.5 每阶段提交

推荐：

```text
Fxx-01 结构和核心实现
Fxx-02 测试、清理和文档
```

协议或大迁移可拆分，但不得跨阶段混入。

阶段验收提交固定顺序：

```text
1. 在 progress 记录 Start HEAD 并实施本阶段；
2. 提交实现和测试；
3. Scope 从 Start HEAD 比较，必须覆盖阶段内全部提交和工作树变化；
4. progress 的 End HEAD 记录通过门禁的实现提交；
5. 单独提交 progress 验收记录并标记 ACCEPTED；
6. 下一阶段以该验收记录提交作为 Start HEAD。
```

## 1.6 每阶段通用验收

```bash
git diff --check
./scripts/build.sh debug
./scripts/run_tests.sh debug
python3 scripts/ci/check-remediation-scope.py Fxx
python3 scripts/ci/check-remediation-tree.py Fxx
```

阶段最终验收增加：

```bash
./scripts/build.sh release
./scripts/run_tests.sh release
```

Scope 除拒绝白名单外变化外，还必须拒绝未完成的白名单动作。F00 安装 checker 后，后续阶段不得修改 checker。

---

# 2. 阶段总览

| 阶段 | 主题 | 完成结果 |
|---|---|---|
| F00 | 基线冻结与机器门禁 | V1.2 成为唯一执行依据 |
| F01 | 协议增量字段与内部类型 | 新旧代码可并存的迁移基础 |
| F02 | Plugin 身份和 Executor 收敛 | Resolver、ModelExecutor、HostExecutor |
| F03 | PluginRuntime 与注册会话 | 单一 Plugin 执行状态权威 |
| F04 | Worker Plugin 收敛 | Directory、Service、Client、RegistrationRpc |
| F05 | Worker Task 收敛 | TaskService + TaskRpc |
| F06 | Worker–Master 会话收敛 | MasterSession |
| F07 | Master Worker 收敛 | WorkerService、WorkerReportRpc、WorkerTaskClient |
| F08 | Master Job、HTTP 与 RuntimeDb | JobService、内运维投影 |
| F09 | App、Config、Main、Standalone | 统一进程组装与正式调用链 |
| F10 | dcpctl 与部署脚本 | 薄 Shell、固定 endpoint、精确 PID |
| F11 | 最终协议清理、CMake、SDK、文档 | 删除旧字段和旧结构引用 |
| F12 | 全量验收与发布 | 离线、E2E、安装升级闭环 |

依赖：

```text
F00
 ↓
F01
 ↓
F02 → F03
 ↓      ↓
F04 → F05 → F06
 ↓
F07 → F08
 ↓
F09 → F10 → F11 → F12
```

---

# 3. F00：基线冻结与执行门禁

## 3.1 目的

让 Agent 在开始改业务代码前就受到文件范围和目录结构约束。

## 3.2 文件动作

新增：

```text
docs/remediation/v1.2/design.md
docs/remediation/v1.2/interface-contract.md
docs/remediation/v1.2/plan.md
docs/remediation/v1.2/progress.md
docs/remediation/v1.2/issues.csv
docs/remediation/v1.2/file-allowlist.csv
docs/remediation/v1.2/acceptance-matrix.csv
docs/remediation/v1.2/baseline.txt
docs/remediation/v1.2/AGENT_RULES.md
docs/remediation/v1.2/trees/F00.txt ... F12.txt

scripts/ci/check-remediation-scope.py
scripts/ci/check-remediation-tree.py
```

## 3.3 实施步骤

1. 按以下固定映射复制执行依据，不自行拼接或遗漏：
   ```text
   DCP目标源码结构与模块职责_V1.2.md → docs/remediation/v1.2/design.md
   DCP数据结构与接口合同_V1.2.md     → docs/remediation/v1.2/interface-contract.md
   DCP整改实施计划_V1.2.md           → docs/remediation/v1.2/plan.md
   DCP综合问题清单_V1.2.csv           → docs/remediation/v1.2/issues.csv
   DCP文件变更白名单_V1.2.csv         → docs/remediation/v1.2/file-allowlist.csv
   DCP阶段验收矩阵_V1.2.csv           → docs/remediation/v1.2/acceptance-matrix.csv
   DCP基线清单_V1.2.txt               → docs/remediation/v1.2/baseline.txt
   AGENT_EXECUTION_RULES_V1.2.md       → docs/remediation/v1.2/AGENT_RULES.md
   工具模板/progress.md                → docs/remediation/v1.2/progress.md
   阶段目录快照/Fxx.txt                → docs/remediation/v1.2/trees/Fxx.txt
   工具模板/check-remediation-*.py     → scripts/ci/
   ```
2. `check-remediation-scope.py`：
   - 接收阶段号；
   - 读取 CSV；
   - 从 progress 读取当前阶段 `Start HEAD`；
   - 比较 `git diff --name-status -M <Start HEAD>`，覆盖已提交、暂存和未暂存变化；
   - 纳入非忽略未跟踪文件；
   - 不允许白名单外文件；
   - 校验 MOVE/RENAME 的 source/target；
   - 校验每个白名单动作均已完成；
3. `check-remediation-tree.py`：
   - 读取累计文件清单；
   - 比较 `git ls-files`；
   - 检查累计禁止路径；
4. 创建进度表，全部阶段为 TODO，F00 为 DOING，F00 Start HEAD 为固定基线；
5. 直接从 Git commit/tree 记录 448 个 tracked files 的 blob Hash，不允许出现 `MISSING`。

## 3.4 完成目标

```text
已删除的旧 R/P 文档不恢复，当前进度只有 V1.2
每个阶段有机器可检查的修改范围
每个阶段有累计文件结构快照
Agent 无法自行增删改名
```

## 3.5 验收标准

```text
scope checker 在提交后仍能看到阶段内修改
scope checker 对白名单外测试文件修改返回失败
scope checker 对缺少必需 MODIFY/ADD/DELETE/MOVE 返回失败
tree checker 对额外 Legacy 文件返回失败
tree checker 对应删除但重新出现的文件返回失败
固定基线 Debug 全部通过并记录实际数量
固定基线 Release 全部通过并记录实际数量
```

## 3.6 禁止

```text
修改 src/
修改 Proto
提前创建后续业务文件
恢复当前基线已删除的历史文档
```

---

# 4. F01：协议增量字段与内部类型

## 4.1 目的

先新增最终协议所需字段和进程内类型，但暂不删除旧字段，确保每个后续阶段都能独立构建。

## 4.2 文件动作

新增：

```text
src/master/Job/JobTypes.h
src/master/Worker/WorkerTypes.h
src/worker/Plugin/PluginTypes.h
src/plugins/Core/PluginTypes.h
src/plugins/Core/PluginExecutor.h

test/common/unit/ProtocolV12ContractTest.cpp
test/master/unit/WorkerTypesTest.cpp
test/worker/unit/PluginTypesTest.cpp
test/plugins/unit/PluginTypesTest.cpp
```

修改：

```text
src/common/Protocol/plugin_descriptor.proto
src/common/Protocol/MasterWorker/worker_control.proto
src/common/Protocol/WorkerPlugin/plugin_registration.proto
src/common/Protocol/WorkerPlugin/plugin_runtime.proto
src/common/Protocol/PluginDescriptorValidation.h
src/common/Protocol/PluginDescriptorValidation.cpp
src/common/Protocol/ProtocolValidation.h
src/common/Protocol/ProtocolValidation.cpp

src/common/CMakeLists.txt
src/master/CMakeLists.txt
src/worker/CMakeLists.txt
src/plugins/CMakeLists.txt
test/common/CMakeLists.txt
test/master/CMakeLists.txt
test/worker/CMakeLists.txt
test/plugins/CMakeLists.txt
```

## 4.3 固定协议增量

本阶段只增加：

```text
PluginDescriptor.contract_digest = 3
ModelDescriptor.model_info_json = 2
RegisterPluginRequest.process_id = 10
PluginInstanceSnapshot.process_id = 12
PluginHandshakeRequest.expected_contract_digest = 7
PluginHandshakeResponse.contract_digest = 7
```

禁止删除、改名或 reserved 旧字段；最终删除在 F11。

## 4.4 类型实现

严格实现接口合同中的：

```text
master::WorkerTypes
master::JobTypes
worker::PluginTypes
plugin::PluginTypes
plugin::PluginExecutor
```

类型文件中禁止：

```text
线程
互斥锁
RPC
数据库
服务类
```

## 4.5 完成目标

```text
最终字段号被占位并测试
各进程已有唯一内部类型落点
当前旧实现仍可编译
后续阶段不再自行定义同义结构
```

## 4.6 专项测试

```text
route_key 生成
plugin_id <= 0
Model capability
Host capabilities trim/sort/deduplicate
Proto 新字段序列化/反序列化
旧字段仍可编译和读取
```

## 4.7 禁止

```text
删除 Callback.h
删除旧 Proto 字段
迁移业务调用
新增 common 业务类型
```

---

# 5. F02：Plugin 身份与 Executor 收敛

## 5.1 目的

删除 Model/Host 重复身份 Registry、Package、Loader，将具体包解析和 ABI 适配收敛到两个 Executor。

## 5.2 目标结构

```text
plugins/
├── Identity/
│   ├── PluginIdentityResolver.h
│   └── PluginIdentityResolver.cpp
├── Model/
│   └── Executor/
│       ├── ModelExecutor.h
│       └── ModelExecutor.cpp
└── Host/
    └── Executor/
        ├── HostExecutor.h
        └── HostExecutor.cpp
```

## 5.3 文件迁移

当前基线中 `PluginCatalog` 已删除，因此直接新增：

```text
plugins/Identity/PluginIdentityResolver.h
plugins/Identity/PluginIdentityResolver.cpp
```

新增：

```text
plugins/Model/Executor/ModelExecutor.h/.cpp
plugins/Host/Executor/HostExecutor.h/.cpp

test/plugins/unit/PluginIdentityResolverTest.cpp
test/plugins/unit/ModelExecutorTest.cpp
test/plugins/unit/HostExecutorTest.cpp
```

删除：

```text
plugins/Model/Registry/ModelRegistry.h/.cpp
plugins/Model/Package/ModelPackageInfo.h
plugins/Model/Package/ModelPackageParser.h/.cpp
plugins/Model/Package/SharedLibraryHandle.h/.cpp
plugins/Model/Runtime/ModelLoader.h/.cpp
plugins/Model/Runtime/ModelExecutionRuntime.h/.cpp

plugins/Host/Registry/HostIdentity.h
plugins/Host/Registry/HostRegistry.h/.cpp
plugins/Host/PluginManifestLoader.h/.cpp
```

现有 Host/Model Service 暂时改为调用 Executor，在 F03 删除。

## 5.4 PluginIdentityResolver

严格只实现：

```text
type + name + package_version
    → plugin_id / enabled
```

数据库 Schema 保持 v4：

```text
plugin_id
plugin_type
name
package_version
enabled
```

禁止：

```text
List
写数据库
运行状态
route 选择
缓存管理器
```

## 5.5 ModelExecutor

统一承担：

```text
model_info.json 读取和规范化
名称和 package_version 提取
模型包路径校验
身份解析
动态库加载
ABI 符号校验
模型对象生命周期
Descriptor 构造
Execute/Healthy
结果大小边界
```

本阶段执行并发暂时由旧调用链控制；F03 后统一交给 PluginRuntime。

## 5.6 HostExecutor

统一承担：

```text
plugin.yaml 读取
名称、版本、capabilities 提取
身份解析
动态库加载
IPlugin ABI 校验
IPlugin 生命周期
Descriptor 构造
Execute/Healthy
```

## 5.7 完成目标

```text
生产代码无 ModelRegistry/HostRegistry/PluginCatalog
生产代码无 ModelPackageParser/ModelLoader/PluginManifestLoader
身份查询只有 PluginIdentityResolver
具体包差异只有 ModelExecutor/HostExecutor
```

## 5.8 专项测试

```text
Model/Host 同名不冲突
版本精确匹配
disabled/not found/database error
模型 JSON 规范化和 digest
Host capability 去重
缺失动态库
缺失 ABI 符号
执行成功/失败
析构释放动态库和实例
--verify 可通过 Load 后立即销毁完成
```

## 5.9 搜索门禁

```bash
rg "PluginCatalog|ModelRegistry|HostRegistry|ModelLoader|ModelPackageParser|PluginManifestLoader" src/plugins test/plugins
```

除历史文档外无命中。

---

# 6. F03：PluginRuntime 与 RegistrationSession

## 6.1 目的

让 ModelHost 和 PluginHost 共享一个执行、排队、状态和 RPC Runtime。

## 6.2 文件动作

移动：

```text
plugins/Core/Registration/RegistrationSession.h
  → plugins/Core/RegistrationSession.h

plugins/Core/Registration/RegistrationSession.cpp
  → plugins/Core/RegistrationSession.cpp
```

新增：

```text
plugins/Core/PluginRuntime.h
plugins/Core/PluginRuntime.cpp
test/plugins/unit/PluginRuntimeTest.cpp
```

删除：

```text
plugins/Core/Registration/CMakeLists.txt
plugins/Core/Execution/ExecutionStore.h/.cpp
plugins/Core/Execution/PluginResultJson.h/.cpp

plugins/Model/ModelHostService.h/.cpp
plugins/Host/PluginHostService.h/.cpp
plugins/Model/Registration/RegistrationHelper.h/.cpp

对应旧单元测试
```

修改：

```text
plugins/Model/ModelHostMain.cpp
plugins/Host/PluginHostMain.cpp
plugins/Core/RegistrationSession.h/.cpp
plugins/CMakeLists.txt
plugins/Model/CMakeLists.txt
plugins/Host/CMakeLists.txt
test/plugins/CMakeLists.txt
```

## 6.3 PluginRuntime 实现

公开只保留：

```text
PluginRuntime.h
PluginRuntime.cpp
```

`.cpp` 私有实现：

```text
RuntimeRpc
ExecutionRecord
QueueItem
Permit
worker thread
condition variable
```

禁止新增：

```text
RuntimeService.h
ExecutionScheduler.h
ExecutionStore.h
PluginResultJson.h
```

## 6.4 执行合同

```text
同步和异步共享 maxRunning
排队共享 maxQueued
FIFO
重复 execution_id 拒绝
Payload/Result 有大小边界
Stop 取消排队、等待运行、拒绝新请求
```

## 6.5 RegistrationSession

更新注册链路：

```text
Descriptor 来自 Executor
instance_id 启动时生成
process_id = getpid()
contract_digest 使用 Descriptor
rpc_endpoint 使用 advertise_endpoint
```

续租和注销只使用 instance_id；F11 前可继续填充旧兼容字段，但业务不得依赖它们。

## 6.6 临时 Main

F03 允许 ModelHostMain/PluginHostMain 暂时直接组装：

```text
Executor
PluginRuntime
RegistrationSession
```

F09 再迁入 App 类。

## 6.7 完成目标

```text
只有一个 Plugin Runtime RPC 实现
同步/异步只有一个容量权威
Execution 状态只有 PluginRuntime 一份
Model/Host Service 全部删除
```

## 6.8 专项测试

```text
Handshake instance/digest
同步成功/失败
异步 Start/Get
FIFO
队列满
重复 ID
结果预算
Health
Stop 取消排队
Stop 等待运行
ModelExecutor/HostExecutor 参数化 Runtime 测试
SIGTERM → Unregister
```

---

# 7. F04：Worker Plugin 收敛

## 7.1 目的

把 Worker Plugin 的 Registry、Manager、RuntimeStore、Health、Snapshot 多层收敛为：

```text
PluginDirectory
PluginService
PluginClient
PluginRegistrationRpc
PluginTypes
```

## 7.2 文件结构迁移

移动：

```text
worker/Plugin/Directory/PluginDirectory.*
  → worker/Plugin/PluginDirectory.*

worker/Plugin/Client/PluginClient.*
  → worker/Plugin/PluginClient.*
```

重命名：

```text
worker/Plugin/Registration/PluginRegistrationService.*
  → worker/Plugin/PluginRegistrationRpc.*
```

新增：

```text
worker/Plugin/PluginService.h/.cpp
test/worker/unit/PluginServiceTest.cpp
test/worker/unit/PluginRegistrationRpcTest.cpp
```

删除：

```text
PluginRegistry.*
PluginManager.*
Store/PluginRuntimeStore.*
PluginKind.h
PluginExecutionTypes.h
Client/PluginChannelPool.*
Health/PluginHealthMonitor.*
Registration/PluginRegistrationValidator.*
Registration/RegistrationOptions.h
Snapshot/PluginSnapshotBuilder.*

对应旧测试
test/worker/unit/PluginRuntimeStoreTest.cpp
```

## 7.3 迁移顺序

1. Registry 与 PluginRuntimeStore 的状态表和索引迁入 Directory；
2. Directory 使用 F01 `PluginTypes`；
3. Directory 删除 callback；
4. Client 合并 Channel 缓存；
5. Service 组合 Directory/Client 和健康线程；
6. RegistrationRpc 调用 Service；
7. WorkerApp、Task 旧调用迁入 Service；
8. 测试通过后删除旧类。

## 7.4 状态权威

只有：

```text
PluginDirectory
```

保存：

```text
当前实例
租约
健康失败计数
route 索引
选择游标
```

PluginService 不复制 map。

## 7.5 健康检查

健康线程是 `PluginService.cpp` 私有实现：

```text
捕获 HealthTargets
锁外调用 PluginClient
按 token 回写成功/失败
达到阈值条件驱逐
```

## 7.6 完成目标

```text
Worker Plugin 生产头文件只有五个核心文件
无 Manager/Registry/PluginRuntimeStore/HealthMonitor/SnapshotBuilder
无动态 callback setter
无 port 和 routeKey 重复状态
```

## 7.7 专项测试

```text
注册/幂等/冲突
endpoint 唯一
digest 冲突
续租
租约过期
多实例选择
健康成功/失败阈值
条件驱逐竞态
Handshake 失败不入 Directory
Stop 清空
CaptureProjection 一致性
callback/RPC 异常不破坏状态
```

---

# 8. F05：Worker Task 收敛

## 8.1 目的

把旧 RPC `TaskService` 改名为 `TaskRpc`，把 Capacity、Coordinator、Executor 合入新的核心 `TaskService`。

## 8.2 文件动作

移动：

```text
worker/Task/TaskService.h
  → worker/Task/TaskRpc.h

worker/Task/TaskService.cpp
  → worker/Task/TaskRpc.cpp

test/worker/unit/TaskServiceTest.cpp
  → test/worker/unit/TaskRpcTest.cpp
```

新增：

```text
worker/Task/TaskService.h/.cpp
test/worker/unit/TaskServiceTest.cpp
```

删除：

```text
TaskCapacity.h/.cpp
TaskCoordinator.h/.cpp
TaskExecutor.h/.cpp

TaskCapacityTest.cpp
TaskCoordinatorTest.cpp
TaskExecutorTest.cpp
```

修改：

```text
TaskTypes.h
WorkerApp.h/.cpp
Snapshot 相关临时调用
worker/CMakeLists.txt
test/worker/CMakeLists.txt
WorkerAppLifecycleTest.cpp
```

## 8.3 私有实现

只能在 `TaskService.cpp` 内部建立：

```text
Permit
Reservation
Binding
PollLoop
```

不得创建公开文件。

## 8.4 正确性合同

必须逐项满足接口合同第 10 节：

```text
RAII permit
same-job single-flight
same-job 顺序重试结果回放
同 jobId 不同命令冲突拒绝
select 异常收敛
start 异常收敛
query 异常不杀线程
Stop 终态事件
revision 单调
event handler 异常隔离
```

## 8.5 TaskRpc

只负责：

```text
Ready Gate
Worker instance fencing
Proto ↔ Task 内部类型
调用 TaskService
```

TaskRpc 不持有 Task map 和容量。

## 8.6 完成目标

```text
Worker Task 只有 TaskTypes、TaskService、TaskRpc
Task 状态和容量只有 TaskService 一份
Task Core 头文件无 Proto
```

## 8.7 专项测试

```text
同步容量
异步容量
32 个同 jobId 并发
Start 已分发但响应丢失后的顺序重试只分发一次
任务终态后的同 jobId Start 回放首次结果
同 jobId 不同 route/payload 拒绝且不重新分发
Select 抛 std::exception
Select 抛非 std::exception
Start 抛异常
Query 抛异常
Stop 与 Start 并发
Stop 与 Poll 并发
停止终态数量和 revision
NotReady 三 RPC
instance mismatch 三 RPC
```

关键并发用例连续 100 次。

---

# 9. F06：MasterSession 收敛

## 9.1 目的

把 Worker 到 Master 的注册、快照和 JobEvent 上报统一为一个会话模块。

## 9.2 文件动作

新增：

```text
worker/Master/MasterSession.h/.cpp
test/worker/unit/MasterSessionTest.cpp
```

删除：

```text
worker/Control/MasterControlClient.*
worker/Control/RegistrationRecovery.*
worker/Control/SnapshotReporter.*
worker/Control/SnapshotState.*
worker/Control/JobEventDispatcher.*
worker/Control/README.md

对应旧测试
```

修改：

```text
WorkerApp.h/.cpp
TaskService.h/.cpp
PluginService.h/.cpp
worker/CMakeLists.txt
test/worker/CMakeLists.txt
WorkerAppLifecycleTest.cpp
```

## 9.3 构造顺序

固定：

```text
MasterSession(options)
PluginDirectory
PluginClient
PluginService
TaskService(event → MasterSession.Publish)
MasterSession.Start(PluginService, TaskService)
```

不得通过可变 setter 建立依赖。

## 9.4 上报模型

Snapshot：

```text
周期捕获完整 PluginProjection
读取 TaskLoad
revision + 1
RPC 上报
```

JobEvent：

```text
TaskService 调用 Publish
只入队
单独线程按 revision 上报
失败按有限退避重试
```

## 9.5 停止模型

```text
停止 Snapshot
TaskService 已收敛并 Publish 终态
flush JobEvent 到 deadline
UnregisterWorker
停止 Event thread
```

## 9.6 完成目标

```text
Worker 到 Master 只有 MasterSession 一个业务模块
无 SnapshotState 第二份状态
无 MasterControl 命名
JobEvent 不在 Task 线程同步发 RPC
```

## 9.7 专项测试

```text
Register/Unregister
Master epoch
Snapshot revision
Snapshot 失败重试
JobEvent 顺序
JobEvent 重试
队列上限
Stop flush
Stop deadline
Master 重启重新注册
Plugin/Task Snapshot 一致性
```

---

# 10. F07：Master Worker 收敛

## 10.1 目的

将 Master 侧 Worker 状态、选择、生命周期、远程调用收敛为三个明确模块：

```text
WorkerService
WorkerReportRpc
WorkerTaskClient
```

## 10.2 文件动作

新增：

```text
master/Worker/WorkerService.h/.cpp
test/master/unit/WorkerServiceTest.cpp
test/master/support/WorkerTaskTestServer.h
```

重命名/移动：

```text
master/Gateway/WorkerControlGateway.*
  → master/Worker/WorkerReportRpc.*

master/Worker/WorkerClient.*
  → master/Worker/WorkerTaskClient.*
```

删除：

```text
master/Worker/WorkerDirectory.*
master/Worker/WorkerRouter.*
master/Worker/WorkerExecutionPort.h
master/Worker/WorkerSession.h
master/Worker/WorkerSessionInvalidator.*
master/Scheduler/WorkerChannelPool.*
master/Application/Model/ModelIndex.h
master/Application/Plugin/PluginAvailabilityView.h
test/master/unit/FakeWorkerExecutionPort.h

对应旧 WorkerDirectory/Router/ChannelPool/ControlGateway 测试
```

修改：

```text
JobManager 临时调用
MasterApp
master/CMakeLists.txt
Master 集成和系统测试
```

## 10.3 WorkerService

F07 生效的固定构造接口为：

```cpp
WorkerService(
    WorkerServiceOptions options,
    JobRegistry& jobs);
```

F08 增加 `RuntimeDb` 后，该接口由接口合同规定的最终三参数构造函数替换；不得在 F07 提前要求不存在的 RuntimeDb，也不得保留两个重载形成双轨。

迁移顺序：

1. Directory 状态表、revision、TTL、route 索引迁入；
2. Router 选择策略迁入；
3. SessionInvalidator 的 Job 失效语义迁入；
4. 增加 Start/Stop 过期线程；
5. 所有操作使用 `WorkerTypes`；
6. 暂时不接 RuntimeDb，F08 接入。

## 10.4 WorkerTaskClient

将：

```text
WorkerClient
WorkerChannelPool
WorkerExecutionPort
```

合并为一个具体类。

不允许为了单测恢复抽象接口。单测使用本地 Fake Worker RPC Server。

## 10.5 WorkerReportRpc

只做 Proto Adapter：

```text
Register/Unregister/Snapshot → WorkerService
JobEvent → JobRegistry
```

所有生产依赖使用引用，不接受可空指针。

## 10.6 完成目标

```text
Master Worker 业务无 Directory/Router/Lifecycle 平行类
WorkerTaskClient 只有 h/cpp
Master 核心头无 Worker Proto
WorkerReportRpc 不保存状态
```

## 10.7 专项测试

```text
注册/替换/only_if_absent
完整 Snapshot
duplicate/stale/conflict
first snapshot grace
TTL expire
route not found/full
最小负载 + round robin
instance mismatch
旧会话 Job 失败
WorkerTaskClient 三 RPC
Channel 复用
RPC timeout
ReportRpc Proto 映射
```

---

# 11. F08：Master Job、HTTP 与 RuntimeDb

## 11.1 目的

完成 Master 内部类型收敛，并增加只读运维投影。

## 11.2 文件动作

重命名：

```text
master/Job/JobManager.h/.cpp
  → master/Job/JobService.h/.cpp

test/master/unit/JobManagerTest.cpp
  → test/master/unit/JobServiceTest.cpp
```

移动：

```text
master/Gateway/HttpGateway.h/.cpp
  → master/Http/HttpGateway.h/.cpp
```

新增：

```text
master/Runtime/RuntimeDb.h/.cpp
test/master/unit/RuntimeDbTest.cpp
```

修改：

```text
JobRegistry.h/.cpp
JobService.h/.cpp
WorkerService.h/.cpp
WorkerReportRpc.h/.cpp
MasterApp.h/.cpp
master/Protocol/master_http.proto
master/CMakeLists.txt
Master HTTP/Job/系统测试
```

## 11.3 JobRegistry 去 Proto

以下头文件不得 include：

```text
worker_control.pb.h
worker_execution.pb.h
google/protobuf/struct.pb.h
```

所有结果统一保存 JSON 字符串。

## 11.4 JobService

同步计算：

```text
WorkerService.Select
WorkerTaskClient.Calculate
返回结果
```

异步：

```text
创建 Job
选择 Worker
绑定 WorkerSession
调用 WorkerTaskClient.Start
确定拒绝则 Job → FAILED
超时或无法确认 Worker 是否接收时返回 kIndeterminate
同一 WorkerSession、同一 jobId 进入有界队列并按有限退避幂等重试
获得确定响应或收到 JobEvent 后结束对账
WorkerSession 失效时由 FailForWorker 结束未终态 Job
```

不确定结果不得直接写入 FAILED。对账队列必须在发送首次 Start 前预留容量；容量不足时不得发送 RPC，可返回确定的本地拒绝。

## 11.5 RuntimeDb

按接口合同 Schema 实现。

WorkerService 的写入点：

```text
Register：RegisterWorker
ApplySnapshot：完整投影
Unregister/Expire/Replace：MarkWorkerOffline
```

RuntimeDb 失败必须隔离。

## 11.6 HttpGateway

只调用 JobService 和 WorkerService 的只读 List；不直接访问 WorkerTaskClient 或 RuntimeDb。

## 11.7 完成目标

```text
JobManager 消失
Gateway 目录只剩空目录并删除
Master Core 无 Proto 业务状态
RuntimeDb 可查询但不参与业务
```

## 11.8 专项测试

```text
Job revision
Start timeout → kIndeterminate
同 WorkerSession/jobId 幂等重试
不确定 Start 不产生错误 FAILED
对账队列容量和 Stop
旧 Worker event 拒绝
终态不可回退
result JSON
Worker 失效 Job 失败
RuntimeDb 启动重建
owner_pid/mode/ready
完整替换
offline → UNKNOWN
写失败隔离
HTTP submit/calculate/query/list
```

---

# 12. F09：App、Config、Main 与 Standalone

## 12.1 目的

统一所有进程的配置、组件组装、启动和关闭边界。

## 12.2 文件动作

移动：

```text
master/MasterApp.*
  → master/App/MasterApp.*

worker/WorkerApp.*
  → worker/App/WorkerApp.*

standalone/StandaloneApp.*
  → standalone/App/StandaloneApp.*

plugins/Host/PluginHostConfig.*
  → plugins/Core/PluginProcessConfig.*
```

新增：

```text
master/App/MasterConfig.h/.cpp
worker/App/WorkerConfig.h/.cpp
standalone/App/StandaloneConfig.h/.cpp

plugins/Model/App/ModelHostApp.h/.cpp
plugins/Host/App/PluginHostApp.h/.cpp
```

删除：

```text
standalone/StandaloneWorkerExecution.h/.cpp
test/standalone/unit/StandaloneWorkerExecutionTest.cpp
```

修改：

```text
MasterMain.cpp
WorkerMain.cpp
StandaloneMain.cpp
ModelHostMain.cpp
PluginHostMain.cpp
config/dcp.yaml
所有模块 CMake
Config/App 测试
```

## 12.3 Main 固定职责

每个 Main 只允许：

```text
解析 --config
LoadXxxConfig
初始化日志
构造 App
Run
捕获顶层异常
```

## 12.4 Standalone

固定调用链：

```text
StandaloneApp
    先启动 WorkerApp
    再启动 MasterApp

Master WorkerTaskClient
    → localhost Worker TaskRpc
```

不建立本地任务接口。

## 12.5 Plugin App

ModelHostApp：

```text
PluginProcessConfig
PluginIdentityResolver
ModelExecutor
PluginRuntime
RegistrationSession
```

PluginHostApp 同理使用 HostExecutor。

## 12.6 配置 Schema

`dcp.yaml`：

```yaml
master:
  http_port: 8710
  worker_report_port: 8711
  runtime_db: /run/dcp/plugin_runtime.db

worker:
  master_endpoint: 127.0.0.1:8711
  endpoint: 127.0.0.1:8720
  max_concurrency: 4

plugin:
  worker_endpoint: 127.0.0.1:8720
  identity_db: /opt/dcp/data/plugin.db
  execution:
    max_running: 4
    max_queued: 64
    worker_threads: 4
```

实例配置：

```text
config/plugins/models/<name>.yaml
config/plugins/hosts/<name>.yaml
```

内容：

```yaml
package_dir: /opt/dcp/plugins/...
listen_endpoint: 0.0.0.0:8721
advertise_endpoint: 10.0.0.11:8721
```

## 12.7 完成目标

```text
各进程根目录只有 Main/CMake/README/必要 Proto
所有 App 和 Config 进入 App/
Standalone 无特殊 Task 路径
Plugin endpoint 固定
```

## 12.8 专项测试

```text
默认值
非法端口
CLI 覆盖 YAML
Model/Host 共享 PluginProcessConfig
App 启动失败回滚
App Stop 幂等
Standalone 真实 localhost RPC
Main smoke
```

---

# 13. F10：dcpctl 与部署脚本

## 13.1 目的

删除 Shell 中的 Plugin 业务和第二套状态机。

## 13.2 新增

```text
config/plugins/models/.gitkeep
config/plugins/hosts/.gitkeep

scripts/deploy/systemd/dcp-master.service
scripts/deploy/systemd/dcp-worker.service
scripts/deploy/systemd/dcp-standalone.service
scripts/deploy/systemd/dcp-model@.service
scripts/deploy/systemd/dcp-host@.service

test/scripts/test_dcpctl_status.py
test/scripts/test_start_stop.py
```

## 13.3 删除

```text
scripts/deploy/dcp-model-ctl
scripts/deploy/dcp-plugins
scripts/deploy/dcp.service
test/scripts/test_dcp_model_ctl.py
src/master/run.sh
src/worker/run.sh
```

## 13.4 dcpctl 命令

固定：

```text
dcpctl start master|worker|standalone
dcpctl stop master|worker|standalone
dcpctl restart master|worker|standalone

dcpctl start plugin <name>
dcpctl stop plugin <name>
dcpctl restart plugin <name>
dcpctl plugin verify <name>

dcpctl status
dcpctl status plugins
dcpctl status workers
dcpctl status --format=json
```

## 13.5 start.sh

只负责：

```text
读取 dcp.env
选择固定配置和二进制
创建 run/log 目录
启动
写纯数字 PID
foreground 时 exec
```

禁止：

```text
while true
自动重启
端口扫描
SQLite
包解析
注册检查
```

## 13.6 stop.sh

只按 PID 文件：

```text
读取纯数字 PID
校验 /proc/<pid>/exe
SIGTERM
等待
必要时 SIGKILL
删除 PID 文件
```

禁止 `pgrep/pkill`。

## 13.7 status

验证：

```text
主进程 PID
/proc/<pid>/exe
RuntimeDb owner_pid
ready
```

默认列：

```text
NAME TYPE ID STATUS PID WORKER ENDPOINT
```

## 13.8 完成目标

```text
dcpctl 为薄 Bash
Shell 不解析 Plugin 包
无动态端口
无 Shell supervisor
无日志状态推导
```

## 13.9 专项测试

```text
manual/systemd
PID 复用
错误 exe
主进程停止不读旧 DB
owner_pid mismatch
RUNNING/STOPPED/UNKNOWN
多实例
orphan plugin_id
JSON 输出
默认列顺序
```

---

# 14. F11：最终协议清理、CMake、SDK、文档

## 14.1 目的

在所有调用方已迁移后，删除旧字段和旧构建边界。

## 14.2 Proto 最终清理

先执行固定目录迁移：

```text
common/Protocol/operation_status.proto
  → common/Protocol/Common/operation_status.proto

common/Protocol/plugin_descriptor.proto
  → common/Protocol/Common/plugin_descriptor.proto
```

同步更新所有 Proto import、CMake 和生成头 include。

`PluginInstanceSnapshot.advertised_endpoint = 8` 在本阶段原位改名为 `rpc_endpoint = 8`：

```text
wire 字段号保持 8，不 reserved 旧名称
同步修改 MasterSession.cpp 发送端
同步修改 WorkerReportRpc.cpp 接收端
同步修改 MasterSessionTest/WorkerReportRpcTest
```

该字段名变化影响 C++ accessor 和 Proto JSON 名称，必须在 F11 同一提交中完成；它不是 F01 的增量字段。

随后严格按接口合同第 19.2 节 reserved。

禁止复用旧字段号。

## 14.3 删除

```text
src/common/Callback.h
test/common/unit/CallbackTest.cpp
```

此时所有 callback 异常隔离应在对应 `.cpp` 私有函数中实现。

## 14.4 CMake

最终核心 target：

```text
dcp_common
dcp_protocol
dcp_plugin_identity
dcp_plugin_core
dcp_model_host_core
dcp_plugin_host_core
dcp_worker_core
dcp_master_core
dcp_standalone_core
```

规则：

```text
Worker 不链接 SQLite
Master 因 RuntimeDb 链接 SQLite
Plugin Identity 因 plugin.db 链接 SQLite
两个 Host 链接同一 Plugin Core
生成 Proto 不使用 -Werror
手写 C++ 统一 warning
```

新增：

```text
cmake/DcpWarnings.cmake
scripts/ci/check-target-dependencies.py
```

## 14.5 SDK

只安装：

```text
plugins/IPlugin.h
plugins/PluginConstants.h
plugins/sdk/DcpModelApi.h
```

禁止安装内部：

```text
PluginRuntime
PluginExecutor
WorkerTypes
Master Types
IdentityResolver
```

## 14.6 文档

更新：

```text
AGENTS.md
CLAUDE.md
CONTEXT.md
README.md
src/**/README.md
scripts/**/README.md
docker/README.md
docs/architecture.md
docs/README.md
docs/reference.md
新增当前基线已删除的 docs/release-notes-2.1.1.md
```

当前基线已删除的旧 R/P 文档不恢复。

## 14.7 版本

```text
VERSION = 2.1.1
Conan 从 VERSION 读取
CMake 从 VERSION 读取
发布包从 VERSION 读取
```

## 14.8 完成目标

```text
旧 Proto 字段全部 reserved
旧类名和旧脚本无活跃引用
Worker 不链接 SQLite
SDK 只有白名单
无新增 warning
最终目录符合 F11 快照
```

---

# 15. F12：全量验收与发布

## 15.1 目的

证明目录、架构、并发、协议、运维和离线发布全部闭环。

## 15.2 生产代码规则

F12 不允许修改生产代码，也不允许修改 scope/tree/target-dependencies checker。

发现问题时必须将 F12 标记为 `BLOCKED`，记录下列归属，但不得直接复用已经 ACCEPTED 的旧阶段白名单：

```text
Plugin 问题 → F02/F03/F04
Task 问题 → F05
Worker Master 问题 → F06
Master Worker 问题 → F07/F08
App 问题 → F09
部署问题 → F10
构建协议问题 → F11
```

负责人必须发布带有明确纠正白名单和新 Start HEAD 的 V1.2.x 执行包后才能继续。这样可避免“退回旧阶段”时 Scope 要求重复执行已经完成的 ADD/DELETE/MOVE。

## 15.3 基线验收

```text
Git clean
分支/HEAD 正确
VERSION 2.1.1
scope PASS
tree PASS
旧禁止路径不存在
```

## 15.4 离线验收

使用临时空 `CONAN_HOME`：

```bash
.offline-env/verify.sh
.offline-env/bootstrap.sh

./scripts/build.sh debug
./scripts/run_tests.sh debug

./scripts/build.sh release
./scripts/run_tests.sh release

./scripts/build/package.sh distributed release
./scripts/build/package.sh standalone release
```

全程禁止网络。

## 15.5 测试稳定性

```text
全量 Debug 连续 5 轮
全量 Release 连续 3 轮
关键并发测试连续 100 轮
```

关键并发：

```text
same-job single-flight
Task Stop/Start
Task Stop/Poll
Plugin 条件驱逐
Worker Snapshot revision
Worker 会话替换
PluginRuntime Stop
MasterSession flush
```

## 15.6 E2E

Standalone：

```text
启动
Plugin 注册
同步计算
异步任务
status RUNNING
停止 Plugin → STOPPED
停止 Worker 或会话失效 → UNKNOWN
重启 Standalone → RuntimeDb 重建
```

Distributed：

```text
Master
两个 Worker
同 Plugin 多实例
负载选择
Worker offline → UNKNOWN
Worker 恢复 → RUNNING
Worker endpoint 新 instance 替换
Job 终态
```

## 15.7 安装升级

```text
全新安装
覆盖安装
plugin.db v3 → v4
v4 保持
升级失败回滚
卸载
manual mode
systemd mode
包内 sqlite3
```

## 15.8 最终 ACCEPTED

全部同时满足：

```text
目录快照差异为零
白名单外变化为零
Debug/Release 全通过
空缓存断网构建通过
E2E 通过
安装升级卸载通过
无旧生产类
无旧运行脚本
无新 warning
git diff --check 通过
```

---

# 16. 进度文件格式

```markdown
| Phase | Status | Start HEAD | End HEAD | Debug | Release | Scope | Tree | Notes |
|---|---|---|---|---|---|---|---|---|
| F00 | ACCEPTED | 0c750a0a8df9c8c832294c0e595e83dd1dfc5085 | <实现提交> | <实际数量> | <实际数量> | PASS | PASS | ... |
```

每个阶段记录：

```text
实际修改文件
提交
测试命令
测试结果
目录差异
未完成项
BLOCKED 原因
```

---

# 17. Agent 阶段指令模板

```text
只执行 Fxx。

必须读取：
1. DCP目标源码结构与模块职责_V1.2.md
2. DCP数据结构与接口合同_V1.2.md
3. DCP整改实施计划_V1.2.md 的 Fxx
4. DCP文件变更白名单_V1.2.csv 中 phase=Fxx
5. 阶段目录快照/Fxx.txt

开始前：
- git clean
- 上一阶段 ACCEPTED
- HEAD 与 progress 一致

执行中：
- 只修改白名单
- 不增加任何未列出的类、目录、字段、兼容层
- 不跨阶段删除旧文件
- 不自行调整接口和状态机

完成后：
- 本阶段专项测试
- Debug build/test
- Release build/test
- scope checker
- tree checker

输出：
- 文件及目的
- 接口实现对照
- 测试命令和结果
- 目录差异（必须为零）
- 未完成项

若合同不可实现：
- 停止
- 标记 BLOCKED
- 提供证据
- 不提交替代设计
```
