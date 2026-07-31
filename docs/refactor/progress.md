# DCP 架构整改统一进度

> 目标依据：`DCP完整架构设计方案_v3.1.md`
> 实施依据：`DCP架构整改实施方案_v2.1.md`
> 状态更新时间：2026-07-31
> 当前基线：分支 `2.1.1`，起始提交 `0de096a`

## 状态规则

仅使用 `TODO / DOING / BLOCKED / DONE / CANCELED`。Phase 只有在代码、测试、CMake、安装、文档、旧代码删除、回滚说明和本进度表全部满足后才能标记为 `DONE`。

## 前置阶段

| 阶段 | 状态 | 当前证据 | 剩余工作 |
|---|---|---|---|
| 文档权威清理 | DONE | `historical-plans.md` | 无 |
| P-1 历史成果对账 | DONE | `reconciliation.md`、`scope-baseline.md` | 无 |
| C0 兼容合同冻结 | DONE | `c0-compatibility-contract.md`、HTTP 回归测试 | 无（旧 HTTP envelope 为当前正式兼容接口，无需 deprecated 观测或下线指标） |
| P00 当前安全网 | DOING | `p00-safety-net.md`、Host 旧行为特征测试 | R08 前补 ModelHost Service 特征测试（P00-04 关闭状态机已补） |

## Track R

| 阶段 | 状态 | 已完成 | 剩余工作 |
|---|---|---|---|
| R01 物理结构迁移 | DONE | Model/Core/Worker Plugin/Gateway/Proto 迁移 | 无 |
| R02 Common 与 UUID | DONE | Identity、stduuid、target/alias、调用迁移 | 无 |
| R03 Plugin 身份 | DONE | Model 结构、Host 正数身份、共享 PluginDescriptor、单次 3 秒 Handshake | 无 |
| R04 Worker Plugin 子组件 | DONE | Store、Directory、ChannelPool、Client、Health、Snapshot、Validator、RegistrationService | 无 |
| R05 PluginManager | DONE | 子组件所有权、生命周期、统一调用与快照入口已收口 | 无 |
| R06 Worker Task | DONE | TaskService/TaskExecutor/TaskCapacity/TaskCoordinator 落位，Control 目录收敛，WorkerComponent 已删除 | 无 |
| R07 Execution 调度 | TODO | 既有混合 ExecutionStore、R07 准入门禁已通过 | Scheduler/Store 分离、AdmissionTicket、关闭语义（准入 Gate 见下章） |
| R08 RuntimeService | TODO | 两套既有 Service | 公共 RuntimeService 与参数化测试 |
| R09 App/Config | TODO | LogConfig、PluginHostConfig | 其余 Config/App 与薄 Main |
| R10 Master 收尾 | TODO | Gateway/Proto 已由 R01 完成 | WorkerChannelPool 归位、Application 空层收敛 |
| R11 Namespace/CMake | TODO | 部分 common alias | 浅 namespace、核心 alias、依赖审查 |
| R12 发布验收 | TODO | 现有 self-managed 主链路 | 升级/回滚、性能和完整发布门禁 |

## Track S

| 阶段 | 状态 | 说明 |
|---|---|---|
| S00～S05 managed Plugin | TODO | 不阻塞 Release R；R05 后方可原型，正式集成依赖 R08 |

## 当前实施增量

R03-D 已重新验收：Worker 只执行一次默认 3 秒 Handshake，brpc 重试关闭；Plugin `RegistrationSession`
唯一负责注册重试。Debug 构建及全量 50/50 测试通过，Standards/Spec 双轴审查无剩余发现。

R04 已完成：Directory 是实时权威；Client 只调用显式实例；Health 独占探测循环；Store 失败可观测且不影响路由；
Snapshot 只消费 Directory 捕获；Validator 集中静态校验；RegistrationService 只做协议适配和协调。
最终 Debug 构建通过、全量测试 54/54 通过，Standards/Spec 双轴复审无剩余 findings。

R05 已完成：`PluginManager` 统一拥有 Registration、Directory、ChannelPool、Client、Health、Store 与 Snapshot；
Worker/Standalone 不再直接装配 Plugin 子组件，`WorkerComponent` 仅作为 R06 前的 Task 兼容门面。Manager 启动失败可回滚并重试，
完整 Stop 与并发 Start 串行化。最终 Debug 构建通过、全量测试 55/55 通过，Standards/Spec 双轴复审无剩余 findings。

R06 已完成：Worker Task 收敛为 `TaskService`、`TaskExecutor`、`TaskCoordinator` 与 `TaskCapacity`；
Worker/Standalone 由 App 组合根分别持有 PluginManager 与 TaskExecutor，Standalone 的异步 Get 路径已闭环。
原 `worker/Service`、`worker/Runtime` 和 `WorkerComponent` 均已删除，控制面组件迁入 `worker/Control`；
实例移除回调支持同步注销并等待在途调用，避免 TaskExecutor 析构竞态。最终 Debug 构建通过、全量测试 55/55 通过，
Standards/Spec 双轴复审无剩余 findings。

## 审查报告整改（批次 A/B）

依据 `docs/DCP_R01-R06已完成模块专项审查报告_073101_v2.md`（核查 2 P0 + 18 P1/P2 全部属实），对 R01-R06 遗留问题整改。批次 A（R07 前可靠性修复）已完成：

| 项 | 内容 | commit |
|---|---|---|
| C01 | `InvokeCallbackNoThrow` 公共回调安全模板（catch... + ERRLOG，供 R03-R06 复用） | `4a13343` |
| A01 | ms-gsl 离线依赖闭包（stduuid 传递依赖 ms-gsl/4.0.0，补 source archive；空 CONAN_HOME 验证待离线环境） | `77f048d` |
| A02 | TaskService Ready Gate（P0：启动期 RPC 已监听但子模块未 Ready 的竞态） | `98aa7bb` |
| A03 | PluginManager 实例移除回调 RAII + 异常隔离（P0 死锁：异常致计数不减永久等待） | `64c590f` |
| A04 | TaskCapacity Acquire/Release 回调 noexcept（析构路径异常致 std::terminate） | `64c590f` |
| A05 | TaskCoordinator startExecution/event/unhealthy 回调隔离（startExecution 异常 FailTask+释放 permit+notify） | `64c590f` |
| A06 | 同 job 并发 single-flight 容量（重试不再额外占容量槽） | `f5a9e27` |
| A07 | 删 WorkerApp 重复 TaskExecutor.Stop | `cf8c50d` |
| A08 | 测试 CMake 旧 include 路径（ModelHost/Registration） | `cf8c50d` |
| R03-02/R04-03 | PluginRegistrationService/PluginDirectory 回调异常隔离 | `64c590f` |

全量测试总数 56；当前存在 1 项注销时序 flaky（`ModelHostWorkerRegistrationTest`，20 次约失败 5 次，固定 2 秒等待所致，见 GATE-02），不可表述为“稳定 56/56”。R01-R06 阻断 R07 的 P0/P1 问题已清除。

批次 B（Proto 解耦，R07 前置）已完成：

| 项 | 内容 | commit |
|---|---|---|
| B02 | PluginManager.Calculate/StartExecution/GetExecution 改返回内部结果（PluginCalculationResult/PluginStartResult/PluginQueryResult），不再以 Plugin Proto Response 出参；PluginClient 作 Proto 适配层；TaskExecutor 分发路径不再构造 Plugin Proto | `fef5d52` |
| B01 | TaskCoordinator/TaskExecutor 解耦 Worker Proto：内部类型 TaskExecutionState/ResultStatus/序列化 JSON result；StartTask/GetTask/CalculateTask 改内部命令/结果；TaskExecutor.h 前向声明 PluginManager、去 proto；TaskService/Standalone/JobEventDispatcher 作 Proto 适配边界 | `3ed9e1f` |

新增共享内部类型：`ExecutionTypes.h`（TaskExecutionState/ResultCode/ResultStatus）、`Task/TaskTypes.h`、`Plugin/PluginExecutionTypes.h`、`common/Protocol/StructJson.{h,cpp}`（Struct↔JSON 文本）。`rg` 验证 `TaskExecutor.h`/`TaskCoordinator.h` 无 proto 头与 `dcp::v1::`/`dcp::plugin::v1::`/`google::protobuf::Struct`。测试总数 56（同上，注销时序 flaky 待 GATE-02 稳定）。

剩余（收尾，并入 R10/R11）：
- **C 收尾**：C02 活跃文档旧名、C03 SDK 归属、C04 Host ID 冲突迁移（注：生产代码无硬编码 1001，仅为部署 remap 设计讨论）、C05 身份收口（capabilities 去重/pluginId>0/ResolveModelRouteKey）、C06 版本号单一权威（分支 2.1.1 / conanfile 2.1.0 / VERSION 1.0.0 三处不一致）、C07 回调 setter 冻结、C08 PluginManager 生命周期（仅 bool m_started，缺 Created/Running/Stopping/Stopped）、C09 Stop 终态事件（TaskCoordinator::Stop 直接清空 binding，无逐 Task 终态，须与 R07 关闭语义共同决策）、C10 C0 状态（已修正为 DONE）。

## R07 准入门禁（依据 `DCP_073102_R07准入专项审查报告.md` 二次核查）

R07 ENTRY：**READY**。门禁项已全部完成（GATE-01 撤销；GATE-02/03/04 修复；GATE-05 已修正）：

| Gate | 结论 | 修复 commit |
|---|---|---|
| GATE-01 model_ctl | NOT REPRODUCED（原"日志解析致稳定失败"归因不准，测试用直接 sqlite 插入；当前环境 15 次未复现） | 撤销 |
| GATE-02 注销测试 | 改为停进程后 in-process 显式 UnregisterPlugin 确定性清空，不再依赖 graceful 注销/租约时序；连续 50 次通过 | `33558f1` |
| GATE-03 same-job single-flight | StartTask 锁内先建 dispatch reservation，owner 锁外选 Plugin+申请容量，其他同 job 等待同一结果；新增确定性并发测试 | `9d4a8be` |
| GATE-04 NotReady 测试 | 补 TaskService NotReady 直接行为测试（三 RPC 拒绝、不触达 TaskExecutor、Ready 切换恢复） | `1aed931` |
| GATE-05 progress 漂移 | C0=DONE、测试记录改为"56 项含 1 flaky→已稳定"、补 R07 准入章节 | `5c65e08` |

完成标准达成：same-job 并发确定性测试通过；注销测试连续 50 次通过；全量 56 项连续 5 轮通过；progress.md 与代码事实、业务决策一致。可进入 R07 本体。
