# DCP V1.2 Agent 执行约束

## 1. 权威顺序

发生冲突时按以下顺序裁决：

1. `DCP数据结构与接口合同_V1.2.md`
2. `DCP目标源码结构与模块职责_V1.2.md`
3. `DCP整改实施计划_V1.2.md`
4. `DCP文件变更白名单_V1.2.csv`
5. 当前 `阶段目录快照/Fxx.txt`
6. 当前阶段执行指令

旧 R/P 文档、V1.0/V1.1 执行包和历史代码注释不得覆盖 V1.2。

## 2. 不可自行改变的内容

```text
目录层级
文件名
类名
公开接口职责及其阶段生效点
数据结构字段语义
Proto 字段号
状态机
错误语义
调用方向
状态权威
阶段边界
```

C++ 编译需要的 `const`、`noexcept`、include、前置声明和私有辅助函数可以补充，但不能改变合同。

## 3. 禁止新增或恢复

```text
common/WorkerSnapshot.h
common/Callback.h（F11 后）
WorkerDirectory
WorkerRouter
WorkerLifecycle
WorkerSessionInvalidator
WorkerExecutionPort
WorkerExecutor
RpcWorkerTaskClient
LocalWorkerTaskClient
WorkerChannelPool
MasterControlClient
SnapshotReporter
SnapshotState
JobEventDispatcher
PluginRegistry
PluginManager
PluginRuntimeStore
PluginHealthMonitor
PluginSnapshotBuilder
TaskCapacity
TaskCoordinator
TaskExecutor
RuntimeService
ExecutionScheduler
ExecutionStore
ModelPackage
ModelLoader
PluginPackage
PluginLoader
ModelRegistry
HostRegistry
PluginSupervisor
dcp-query
dcp-admin
C++ dcpctl
```

## 4. 私有实现规则

允许在既定 `.cpp` 中增加：

```text
匿名命名空间函数
私有嵌套 struct/class
PImpl
RAII guard
局部测试辅助函数
```

这些私有实现不得：

```text
放到新头文件
成为其他模块依赖
形成第二份状态权威
```

## 5. 单阶段执行

开始前：

```text
F00：HEAD 必须等于 V1.2 固定基线
F01–F12：上一阶段 ACCEPTED
git clean
把当前完整 HEAD 作为第一笔阶段修改写入 progress 的当前阶段 Start HEAD
```

执行中：

```text
只修改当前阶段白名单
不跨阶段
不提前删除
不保留双轨
```

完成后：

```text
专项测试
Debug/Release
scope checker
tree checker
目录差异为零
```

Scope checker 必须从 progress 的阶段 `Start HEAD` 比较，不得改为仅比较当前 `HEAD`。
阶段内允许提交，但所有提交仍属于该阶段范围。F00 安装 checker 后，F01–F12 均不得修改 checker。

阶段验收记录规则：

```text
1. 实现提交完成后运行全部门禁；
2. progress 的 End HEAD 记录通过门禁的实现提交；
3. 用一个只修改 progress 的验收记录提交标记 ACCEPTED；
4. 下一阶段 Start HEAD 记录该验收记录提交的完整 HEAD。
```

## 6. BLOCKED 条件

以下任一情况必须停止：

```text
白名单外文件必须修改
当前阶段生效的接口合同无法实现
Proto 字段号冲突
目录目标不可达
需要新增第三方依赖
现有正确性合同互相冲突
```

BLOCKED 报告必须包含：

```text
阶段
文件
合同条款
编译/测试证据
原因
最小修改建议
```

不得提交“先跑起来”的临时绕过。

合同中明确写出的 F07 → F08 接口替换、F11 Proto 字段名原位改名属于计划内迁移，不视为 Agent 自行改变合同。

## 7. 代码质量

```text
公开头文件不放实现细节
业务 Core 头不 include Proto
错误不得静默吞掉
回调异常不得改变核心状态
锁内不得执行外部 RPC/callback
Stop 必须幂等
线程必须可回收
状态变化必须有单一权威
```

## 8. 命名

名称应表达业务对象和动作，禁止用长句式名称弥补职责不清。

优先：

```text
WorkerService
WorkerTaskClient
MasterSession
TaskService
PluginService
PluginRuntime
```

禁止重新创造：

```text
WorkerSessionInvalidationCoordinator
TaskPollingNeverExceedsConfiguredConcurrencyOrCycleBudget
RouteCalculationDispatchResult
```

若一个类型需要长句才能命名，应先检查是否职责过多或只是测试场景。
