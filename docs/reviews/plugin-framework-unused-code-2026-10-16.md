# 插件框架冗余代码审查与整改方案

审查日期：2026-10-16。源码基线：`af4532d679506e6083c241ff0b3a84631f0dfa49`。
问题证据使用上述审查基线的行号；当前实现以模块 README 和现行架构为准。
PF01～PF07 已完成，S1～S4 验收通过。Debug/Release 生产构建、所选消费者及系统场景、依赖门禁、
LLVM 18 检查和 ASan/UBSan 专项均已完成，实际结果及边界见文末与 verification.md。

`PluginOperationVisibility` 仍承担公开根入口与内部子操作的调用边界，不能作为无用定义删除。
真正需要收敛的是已经退出正式装配的入口、仅由测试维持的旧通信分支，以及同一预留或身份的重复保存。
当前两个正式插件都只发布 `Public Compute`，但框架仍完整支持 Workflow 与 Internal，不能据此退役整项能力。

## 目标与范围

目标是回答每项定义或实现是否参与当前行为，并给出保留能力的最小整改路径。
检查范围为 `src/plugins/framework/` 的作者接口、执行入口、装配、登记及相关公共合同，
沿调用关系核对 Platform 的目录、根任务、子任务和协议适配，以及声学、Model 和测试消费者。
现行依据为 [架构](../architecture.md)、[框架说明](../../src/plugins/framework/README.md)、
[公共合同说明](../../src/contracts/README.md) 和 [可理解性标准](../readability.md)。

本方案不改变 HTTP v4、RPC v10、Model ABI、操作权限、发布选择或预算语义，不新增 SDK、抽象层或依赖，
也不把未被当前业务插件使用的 Workflow 能力自动列入删除范围。
本次检查侧重定义与消费关系、正式装配和相关运行分支，不代替全框架并发、异常安全与性能审计。

判定标准：

| 分类 | 含义 | 处理原则 |
| --- | --- | --- |
| 完全无调用者 | `src/` 与 `test/` 仅有声明和实现 | 可直接删除，验证相关消费者编译 |
| 仅测试使用 | 正式装配不经过，但测试正在调用 | 先迁移行为断言，再删除旧分支 |
| 重复状态 | 正式路径仍读写，但与另一字段表示同一事实 | 核对所有权及析构顺序后收敛 |
| 有效能力 | 参与决策、资源或生命周期维护 | 保留，必要时补语义说明 |

## PluginOperationVisibility 的实际用途

定义见 [PluginContract.h](../../src/contracts/PluginContract.h) 第 47～59 行。
它不决定操作是否启用，也不决定使用 Compute 还是 Workflow：

| 维度 | 维护内容 | 当前行为 |
| --- | --- | --- |
| `PluginOperationKind` | 运行机制 | 选择 Compute 或 Workflow 执行器 |
| `PluginOperationVisibility` | 可由什么调用入口访问 | Public 可作为根入口；Internal 只能通过有效父任务调用，跨插件还需依赖声明 |
| `PluginCapabilities.enabledOperations` | 当前实例实际提供的操作及字节上限 | 未启用或预算不支持时拒绝接纳 |

### 已接入的行为

| 行为 | 当前代码证据 |
| --- | --- |
| HTTP 公开计算入口只选择 Public | [NodeDirectory.cpp](../../src/platform/node/NodeDirectory.cpp) 第 344～379 行；[HttpGateway.cpp](../../src/platform/api/HttpGateway.cpp) 第 282～298 行 |
| 根任务拒绝 Internal | [JobService.cpp](../../src/platform/job/JobService.cpp) 第 217～225 行；[TaskCoordinator.cpp](../../src/platform/job/TaskCoordinator.cpp) 第 555～557 行 |
| 同插件 Internal 子调用允许，跨插件 Internal 需声明依赖 | [TaskCoordinator.cpp](../../src/platform/job/TaskCoordinator.cpp) 第 1084～1099 行；依赖按直接父插件 ID 核对 |
| 公开目录隐藏 Internal 与实例未启用操作 | [NodeDirectory.cpp](../../src/platform/node/NodeDirectory.cpp) 第 418～466 行 |
| 登记、编解码、同发布合同比较与投影保留该字段 | [登记 Proto](../../src/contracts/protocol/plugin_registration_messages.proto) 第 12～22 行；[ExecutionCodec.cpp](../../src/transport/ExecutionCodec.cpp) 第 354～406 行；[PluginContract.cpp](../../src/contracts/PluginContract.cpp) 第 57～61 行；[RuntimeDb.cpp](../../src/platform/projection/RuntimeDb.cpp) 第 329、360 行 |

[TaskCoordinatorTest.cpp](../../test/platform/job/unit/TaskCoordinatorTest.cpp) 的
`PublicCrossPluginCallUsesFrozenReleaseAndInternalRequiresIdDeclaration` 与
`InternalCrossPluginDeclarationContainsIdAndReusesRootSnapshot` 分别覆盖跨插件拒绝和声明后允许。
[NodeDirectoryTest.cpp](../../test/platform/node/unit/NodeDirectoryTest.cpp) 的
`PublicCalculationRejectsInternalOnlyAndUnknownExactReleases` 覆盖内部操作不能成为公开计算入口。
这些测试同时列入实施后的合同边界验收，不以审查时的源码检索代替运行结果。

### 当前业务插件的使用边界

[FastAcousticPlugin.cpp](../../src/plugins/FastAcoustic/FastAcousticPlugin.cpp) 第 406～408 行显式声明
`Public Compute`；[ModelMain.cpp](../../src/plugins/model/ModelMain.cpp) 第 102～104 行使用同一默认值。
正式加载器目前不提供 Workflow 执行器；Workflow 与 Internal 的实际组合消费者包括
[M1PluginMain.cpp](../../test/platform/application/system/M1PluginMain.cpp) 及相关单元、系统测试。
因此准确结论是“当前正式业务插件未使用 Internal”，不是“Internal 没有实现或消费者”。

整改方向是在枚举旁补齐上述调用语义，并在框架 README 明确区分 kind、visibility 与 enabledOperations。
如产品后续决定取消 Workflow/Internal，必须另行界定功能退役、依赖授权、协议和系统测试的整体范围。

## 整改清单

以下 P2 表示维护复杂度与覆盖偏离问题，P3 表示局部冗余或说明问题；不据此宣称存在已复现的线上故障。

| 编号 | 级别 | 分类 | 结论与实施顺序 |
| --- | --- | --- | --- |
| PF01 | P2 | 完全无调用者 | 删除 `PluginRuntime::AcquireWireInput` |
| PF02 | P2 | 仅测试使用 | 删除 `ExecutionTracker::Retain` 及只为它维护的弱引用索引，保留真实退出租约 |
| PF03 | P2 | 仅测试使用的旧运行分支 | 将 Workflow 测试迁到 `invokeTask`，再删除旧 `WorkflowInvokePort` 和 `materializeResult` 分支 |
| PF04 | P2 | 仅测试使用的装配和完成路径 | 收敛 PluginRuntime 的旧值入口、独立 Compute 构造与双完成类型 |
| PF05 | P2 | 重复资源表达 | 将已预留会话与输入额度统一为一个租约，保留正文与捕获之后释放的顺序 |
| PF06 | P3 | 无读取者的身份副本 | 移除 `ExecutionExitLease` 内部的 rootTaskId 副本及传播参数 |
| PF07 | P3 | 说明与现行机制不一致 | 清理旧“数据引用发布”“RPC 直取输入”“scope”说明，并补 visibility 合同 |

### PF01 无调用者的 RPC 原文预留入口

证据：[PluginRuntime.h](../../src/plugins/framework/execution/PluginRuntime.h) 第 98～99 行，
[PluginRuntime.cpp](../../src/plugins/framework/execution/PluginRuntime.cpp) 第 487～490 行。
全量检索 `src/`、`test/` 中的 `AcquireWireInput` 只命中声明与实现。
它只是调用 `admission->AcquireInputs(bytes)`；当前正式订阅在接收正文前通过
`PrepareTask` 预留会话及输入，并由 `Task::Execute` 接管完整输入。

删除该方法及旧注释，消除已经没有入口的资源协议；不删除仍用于真实副本及子调用的 `AcquireInputs`。
验收要求为相关目标编译通过，订阅接收前预留与失败释放测试仍通过。无需给被删除的转发函数新增测试。

### PF02 只为 Retain 维护的弱引用索引

证据：[ExecutionTracker.h](../../src/plugins/framework/execution/ExecutionTracker.h) 第 71～72、104 行，
[ExecutionTracker.cpp](../../src/plugins/framework/execution/ExecutionTracker.cpp) 第 88、102、111～120 行。
`Retain` 只有 [PluginRuntimeTest.cpp](../../test/plugins/framework/unit/PluginRuntimeTest.cpp)
第 526～539 行中的两处测试调用；正式路径直接传递并持有 `ExecutionExitLease`。
`m_leases` 仅用于该方法的查询，同时让 `Admit` 和容量回收维护第二张表。

删除 `Retain`、`m_leases` 及对应维护；调整该测试，继续验证未知任务不能取消或查询，
取消后终态不能被迟到成功覆盖，最后一个退出租约释放才进入 Drained。
重复 taskId 拒绝、记录容量回收和报告失败保留容量仍由 `m_records` 维护，不能随弱引用表删除。
收益是减少没有正式消费者的接口、索引分配及异常回滚步骤，不增加替代抽象。

### PF03 Workflow 同时维护两种子调用实现

证据：[WorkflowContext.h](../../src/plugins/framework/WorkflowContext.h) 第 21～24 行，
[WorkflowRuntime.h](../../src/plugins/framework/execution/WorkflowRuntime.h) 第 21～28、43～48、66～69 行，
[WorkflowRuntime.cpp](../../src/plugins/framework/execution/WorkflowRuntime.cpp) 第 603～685 行。
正式 [PluginHostGeneration.cpp](../../src/plugins/framework/application/PluginHostGeneration.cpp)
第 190～203 行只装配 `invokeTask`，并显式传入空 `WorkflowInvokePort`。
旧分支接收完整 `ExecutionOutcome`，自行核对结果大小、接纳结果槽并调用可选 `materializeResult`；
正式分支在结果正文接收前通过 `TaskPayloadReceiverFactory` 预留槽位，再交付 `TaskOutcome`。

`materializeResult` 仅由 [WorkflowRuntimeTest.cpp](../../test/plugins/framework/unit/WorkflowRuntimeTest.cpp)
第 722 行赋值。旧分支有大量测试调用，不能称为完全不可达代码；问题是测试与正式路径使用不同的接收和结果处理过程。

先在既有测试文件中用本地 Payload 和接收工厂模拟 `invokeTask`，保留原行为断言；
再删除 `WorkflowInvokePort`、构造函数对应参数、内部 `invoke`、`materializeResult` 及旧分支。
测试辅助留在匿名命名空间，不新增生产 Adapter 或替代端口。
完成后正式装配与测试共用同一结果接收规则，作者侧 `PluginCaller::Call` 的单次、集合和惰性语义保持。

必须保留的验证包括结果接收前额度拒绝、文件结果恢复 activity 后读取、结果乱序、取消回调、
内联完成、窗口限额、惰性期限、零字节捕获尾部，以及原
`ResultTransportCompletesBeforeActivityResumeAndRetainsZeroByteScopeTail` 的实际生命周期断言。
不能通过删除旧分支测试来替代迁移。

### PF04 PluginRuntime 保留第二组装配和完成路径

证据：[PluginRuntime.h](../../src/plugins/framework/execution/PluginRuntime.h) 第 72～99、111～114 行，
[PluginRuntime.cpp](../../src/plugins/framework/execution/PluginRuntime.cpp) 第 130～150、177～205、259～298、352～364 行。
正式宿主使用“Compute/Workflow 机制 + PluginRuntimeOptions”构造；正式订阅使用
`PrepareTask → Task::Execute → CalculateTaskAsync`。
独立 Compute 构造、`Execute(BoundExecution)` 和便捷 `ExecuteTask` 的外部消费者位于测试。
其中 `Execute` 维持私有 `ExecuteInput` 和 `variant<ExecutionDone, TaskDone>` 双完成表示，
独立 Compute 构造还重复建立能力广告、准入和活动对象。

建议先把测试装配迁到正式构造，任务提交迁到 `PrepareTask/Task::Execute`；
删除独立构造及旧值完成路径，使 Request 只交付 `TaskDone`。
`ExecuteTask` 自身已转发到正式准备路径，可视测试的可读性决定删除，或把便利函数留在测试辅助中；
不把它等同于一套独立执行引擎。

消费者验证必须保留实例失配、发布或编码失配、未启用、授权失败、准备后放弃、重复提交、
回调抛异常、取消与结果竞争，以及拒绝通知捕获仍在析构时 Stop 不能提前成功。
底层 Compute/Workflow 的 `CalculateAsync` 已转到共同 `CalculateTaskAsync`，目前也是测试便利入口，
不是本项必须删除的独立机制，避免为缩小接口机械扩大改动。

### PF05 同一会话租约用两个字段表达

证据：[PluginExecutionLimits.h](../../src/plugins/framework/execution/PluginExecutionLimits.h) 第 39～42 行，
[PluginRuntime.cpp](../../src/plugins/framework/execution/PluginRuntime.cpp) 第 423～434 行。
正式路径把同一个 `AcquireSession(inputSize)` 租约同时写入 `preparedInputLease` 和
`preparedSessionLease`。Compute 与 Workflow 均保留“只有输入预留时再申请零字节会话”的分支，
见 [ComputeRuntime.cpp](../../src/plugins/framework/execution/ComputeRuntime.cpp) 第 266～269 行和
[WorkflowRuntime.cpp](../../src/plugins/framework/execution/WorkflowRuntime.cpp) 第 989～992 行。
仓库当前没有只设置 `preparedInputLease` 的调用者。

保留单个可选的会话预留：存在时接管已同时计费的输入和名额，缺失时按真实输入长度申请新会话。
删除输入单独预留的旧分支及相应字段，Compute Run 和 Workflow Session 只保留必要的生命周期拥有者。
这不是双重扣费缺陷；当前两个 shared_ptr 指向同一个租约，整改收益是减少无实际消费者的状态组合。

租约仍须在输入、完成闭包和通信借用释放之后归还。修改成员与预算保存方式时必须核对逆序析构，
保留文件读取产生的额外内存副本计费、零字节任务名额、超时后捕获保活及停止排空测试。
不能把“保存两次指针”误改成“提前释放唯一租约”。

### PF06 退出租约内的根任务身份没有读取者

证据：[ExecutionTracker.h](../../src/plugins/framework/execution/ExecutionTracker.h) 第 40、49～54、68～70 行，
[ExecutionTracker.cpp](../../src/plugins/framework/execution/ExecutionTracker.cpp) 第 71～76、325～332 行。
`ExecutionExitLease::RootTaskId` 没有调用者，`m_rootTaskId` 只在构造时写入；
当前退出、取消与报告使用 taskId、nodeInstanceId 和所属账本，不读取该副本。

删除退出租约的根身份字段、访问器及 `Admit` 对应参数，更新调用者。
保留 `ExecutionBinding.rootTaskId`、PluginRuntime 请求及作者上下文中的根身份；
后者有 M1 任务溯源消费者，不能按同名一起删除。
验收包括任务溯源内容不变、退出状态报告关联不变、同树零字节子调用尾部仍参与排空。

### PF07 接口注释保留了退出执行链的机制

[PluginExecutor.h](../../src/plugins/framework/PluginExecutor.h) 第 25 行仍称“数据引用由统一运行时发布”，
当前正式结果已经通过 TaskStream 交付本地正文。
[PluginExecutionLimits.h](../../src/plugins/framework/execution/PluginExecutionLimits.h) 第 39 行仍描述
“RPC 直取输入时先预留拥有字节”，对应 PF01 和 PF05 的旧路径。
ExecutionTracker、ComputeRuntime 及相关头文件中仍用 scope 描述准确任务，容易与已经退出公共合同的
TaskScope/scopeId 混淆，见 [architecture.md](../architecture.md) 第 631～632 行。

随对应阶段把注释改为当前任务绑定、正文接收、最终结果和真实尾部合同；
给 visibility 补 Doxygen，明确 Public/Internal 与启用能力的关系。
不全仓替换字符串，不重写历史文档，也不改变仍有独立含义的 Platform 执行作用域。

## 应保留的框架机制

| 定义或机制 | 保留原因 |
| --- | --- |
| `PluginOperationKind` 与 `PluginWorkflowExecutor` | 正式装配支持混合运行机制，按操作分派；Workflow 有完整实现及 M1 消费者 |
| `enabledOperations`、`PluginOperationCapability` 与发布 `limits` | 分别表达完整发布和当前实例实际能力，宿主取更小资源合同，目录及执行入口消费 |
| 内部 `PluginProcessOptions` 策略字段 | YAML 只读取部署允许项，其他字段仍被代码装配和校验使用；未暴露配置不等于无效 |
| `RuntimeAdmission` 与 `RuntimeActivity` | 分别约束逻辑会话/输入总额和实际执行 activity，Workflow 等待需让出后者 |
| `RuntimeDrain` 与 `ExecutionTracker` | 分别等待本地资源尾部和维护任务退出/上游接管事实，不能用一项计数替代另一项 |
| `ExecutionExitLease` | 保证通知、真实返回、资源释放与 Drained 分别发生；PF02、PF06 只清理额外入口和数据 |
| `PluginShutdown`、`HostProcessExitGuard` 与失败保留整代 | 共同保证首次停止期限、排空失败和进程退出行为 |
| `ParseJsonInput` 与 `InputSnapshotWriter` | FastAcoustic 正式执行器使用，分别提供有界解析与原文快照，不能因为位于公共支持目录而删除 |

## 实施阶段与验收

先清理无消费者入口，再迁移旧测试路径，最后收敛资源表达。每阶段更新相关接口注释和模块 README，
不新增转发类、不放宽容量校验、不改变协议编号。

| 阶段 | 依赖与范围 | 可验证的完成条件 | 当前状态 |
| --- | --- | --- | --- |
| S1 清理确定冗余 | PF01、PF02、PF06；Runtime、Tracker 及消费者测试 | 无残留声明/调用；账本去重、容量与退出报告、作者任务溯源行为保持 | 完成；Runtime 定向、任务溯源及最终消费者验收通过 |
| S2 统一 Workflow 子调用 | S1 后；PF03；WorkflowRuntime、作者头、宿主及测试 | 正式宿主与测试都使用 invokeTask；旧端口和 materializeResult 消失；原失败、预算、尾部断言迁移完成 | 完成；Workflow/Runtime 定向、四拓扑及 Sanitizer 验收通过 |
| S3 收敛 Runtime 入口与预留 | S2 后；PF04、PF05；Runtime、Compute/Workflow 及测试装配 | 唯一正式装配与任务准备路径、唯一 TaskDone 完成、单个会话预留；相关容量和停止回归通过 | 完成；框架 12/12，异常、零字节与退出尾部回归通过 |
| S4 文档和消费者验收 | S1～S3；PF07、README、现行架构及验证记录 | 合同说明与实现一致；Debug/Release 相关消费者通过；记录实际命令、选中数量和未覆盖范围 | 完成；实际命令、最终复验和边界已写入 verification.md |

### 计划执行的验证

以下为原定验收矩阵；实际执行按影响范围合并选择，通过后只复验受影响项，详见文末及验证记录。
使用当前 [run_tests.py](../../scripts/run_tests.py) 入口，并检查非空选择及退出码。

```bash
# S1：框架消费者、退出和任务溯源
./scripts/run_tests.py debug --suite plugin_framework -- --parallel 3
./scripts/run_tests.py debug --regex '^dcp_platform_m1_(same_instance|cross_plugin|remote|combined_remote)_test$' -- --parallel 2

# S2、S3：框架、正文流与正式系统拓扑
./scripts/run_tests.py debug --suite plugin_framework -- --parallel 3
./scripts/run_tests.py debug --regex '^dcp_transport_(task_stream|subscription_stream)_test$' -- --parallel 2
./scripts/run_tests.py debug --regex '^dcp_platform_(m1|data|cancellation|nested)_(same_instance|cross_plugin|remote|combined_remote)_test$' -- --parallel 2

# S4：生产程序、正式插件及公共合同消费者
./scripts/build.sh debug
./scripts/build.sh release
./scripts/run_tests.py debug --suite contracts --suite plugin_framework --suite model --suite fast_acoustic -- --parallel 3
./scripts/run_tests.py release --suite contracts --suite plugin_framework --suite model --suite fast_acoustic -- --parallel 3
```

同步定向运行 `dcp_platform_job_task_coordinator_test`、`dcp_platform_node_directory_test`、
`dcp_transport_execution_codec_test`，保留 Public/Internal、启用子集和未知枚举的合同边界。
变动手写文件按 LLVM 18 执行格式检查；S2/S3 改变资源捕获与析构顺序时，在既有 ASan/UBSan 配置中
重建并定向执行框架 Runtime、Workflow、订阅和宿主生命周期测试，沿用项目现行泄漏抑制及错误即停设置。
只有出现新的并发风险或失败证据时再扩大专项验证，不把完成本轮整改等同于全仓性能、TSan 或多机实网验收。

## 实施记录与验收结果

静态审查后，用户授权实施全部整改。WSL 经执行权限检查后可用，Linux Git 确认初始工作区只有本方案和文档索引改动；
Windows Git 对 WSL 脚本权限的修改报告未作为真实源码差异处理。实施与验证阶段未提交、部署或发布。

正式实现删除旧入口、租约查询索引及退出租约根身份；Workflow 保留唯一 invokeTask，原测试通过接收工厂交付结果。
测试辅助只留在匿名命名空间，复用已有 DeliverTaskResult/TaskResultAdapter，不新增生产适配器。
Runtime 只保留机制装配和准备任务入口，完成统一使用 TaskDone；会话预留移动到机制，并保持输入、捕获之后释放。

回归迁移保留了结果接收前额度、文件恢复 activity、窗口与惰性期限、零字节通信捕获尾部、退出报告失败和停止期限断言。
额外覆盖错误实例在预留前拒绝、实际运行时恰好一份输入和会话计费，以及完成通知抛异常后会话排空。
阻塞退出报告测试改为异步提交准备任务，避免测试线程自身释放任务时等待只有自身才能放行的报告。

证据目录为 `build/verification/plugin-framework-cleanup/`；实际命令、退出码、耗时与日志路径保存于
`validation-results.json`，可读命令和覆盖范围见 [验证记录](../verification.md)。

| 最终验收范围 | 实际结果 |
| --- | --- |
| Debug/Release 生产构建 | 两配置三个正式程序均通过 |
| Debug 所选消费者与系统场景 | 合计 46 项均通过：框架 12 项、合同/Model/声学 13 项、通信/Platform/四拓扑 21 项；消费者首次 12/13，Model CLI 夹具修正后仅复验失败项 1/1 |
| Release 所选消费者与系统场景 | 25/25 和 21/21 通过 |
| 依赖方向与链接门禁 | 生产禁链、源码归属、实际头闭包、独立测试链接和动态库检查通过 |
| LLVM 18 | 18 个手写文件格式通过；9 个改动编译单元完成分析，Runtime 测试两处 optional 访问修正后该单元复验通过，无新增抑制 |
| ASan/UBSan | Runtime、Compute、Workflow、订阅、宿主生命周期 5/5；泄漏检测、错误即停，沿用既有 BrpcLeak.supp |
| 最后一次仅修改测试的 optional 显式检查 | Debug/Release/ASan Runtime 各 1/1；该文件 tidy、格式与最终源码审查通过 |

Model CLI 测试曾假设旧日志路径；已在测试中显式指定临时日志文件，保持正式进程默认值及拒绝行为。
首次迁移中的超额结果错误码断言、阻塞报告测试调度、空绑定测试入口，以及静态分析指出的测试 optional 访问均已修正。
失败日志保留，最终验收按对应复验日志判定。命名、复杂度及无效 move 等非阻断提示不扩展成范围外清理。

本方案无剩余实施事项。未执行全仓全量、TSan、aarch64、多机实网、安装包或正式 Global 业务链验收；
Sanitizer 复用当前 Debug Conan 依赖，第三方共享库未重新插桩。本次按追加授权提交整改，未部署或发布。
