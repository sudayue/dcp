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
| C0 兼容合同冻结 | DOING | `c0-compatibility-contract.md`、HTTP 回归测试 | 补 deprecated 观测；补外部 Model id 的 Owner/证据记录 |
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
| R07 Execution 调度 | TODO | 既有混合 ExecutionStore | Scheduler/Store 分离、AdmissionTicket、关闭语义 |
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
