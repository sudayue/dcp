# DCP 业务事实归属审查与整改方案

> 状态：S0—S6 已完成实施与本轮验证。第 1—8 节保留审查基线与目标，第 9 节记录本轮执行。审查基线：`d34f94a0`，分支 `v2.0.0`，审查开始时工作区干净。
> 审查阶段仅阅读代码、现行文档并编写方案；当时未修改生产代码或运行测试。后续实施与实际验证见第 9 节。
> 审查交付复查时出现其他并行改动，主要涉及 Model 身份/CLI 与部署工具。本任务未修改或回退这些文件；F07 已按移除 Model YAML 的现状收窄，影响见第 8 节。其余源码行号以基线提交为准。
> 2026-10-21 后续架构与实现优化以 `23e6d167` 的干净工作区开始；范围、进度和独立验证见第 10 节，不以第 9 节历史结果代替本轮证据。

## 1. 结论与审查口径

问题确实超出插件操作表。当前主要问题是：上游已经完成选择、接纳或归一化，下游拿到的仍是名称、零散字段或完整目录，必须再次查找、拼装和维持关联。另一些位置把同一事实维护为多个可独立修改的字段，已经出现规则不一致。

本次归为 8 组：Job 完成事实、所选操作合同、执行绑定、进度、Workflow 准入、子流握手、启动配置、运维投影。先修复已确认的规则不一致，再沿完整执行链收敛事实；不以合并所有表、增加统一 Context 或继续拆文件作为整改目标。

“确认”分两类：**规则不一致**是源码已有不同判断；**结构问题**是可以定位的重复组装或重复决策。后者不等于已经发生运行错误。本次没有动态复现、并发正确性证明或性能测量。

### 范围与边界

| 范围 | 审查重点与结果 |
|---|---|
| `contracts`、`plugins/framework`、FastAcoustic、Model | 完整操作合同、实例有效配置、准备任务、内部机制、启动输入；发现 F02/F05/F07 |
| `platform/job`、`task`、`application`、`api` | 接纳、绑定、完成、取消、期限、查询及结果交付；发现 F01/F02/F03/F04/F07 |
| `platform/node`、`execution` | 精确实例选择、信用、在途调用和本地任务账本；发现 F02/F03 |
| `transport` | 任务合同、子流握手和冻结后的使用；发现 F02/F06 |
| `platform/projection`、部署脚本 | 目录快照、SQLite 投影、配置和进程状态组合；发现 F08 |
| `infra/storage`、`payload`，身份与部署数据 | 复核看似重复的计数、身份索引、安装意图和实际进程事实；未将这些整体判为应合并对象 |

覆盖方式是模块接口与关键完整路径的静态审查，包含相应测试和模块 README；不是逐行审计全仓所有分支。数值算法、第三方库内部实现、线上数据和真实性能不在此次结论范围。历史整改记录不作为当前实现通过证据。

### 判定标准

1. 同一个业务事实应有一个维护入口；索引可以多份，索引只定位权威记录。
2. 选择/接纳边界输出后续所需的完整事实；消费者不负责重新关联原始集合。
3. 不可变快照、跨进程副本和单向投影可以存在；需要明确来源、有效期和更新方向。
4. 信任边界仍须校验；阻塞后的取消、实例代次和期限复核仍须保留。
5. 业务完成、实际执行退出、通信排空、报告确认、文件读取权各自有独立含义，不能通过减少表或 bool 将其合并。

## 2. 问题总表

优先级反映行为风险；实施顺序还考虑依赖。P1 表示应优先修复的确定规则问题，P2 表示有证据的结构或可观测性问题，不表示已经动态证明业务故障。

| 编号 | 问题与调用方负担 | 判定 | 主要责任位置 | 实施阶段 |
|---|---|---|---|---|
| F01 | Job 完成被拆为状态、可选结果和失败字段；Publishing 不保存完成证据，取消与超时推断不同 | P1，规则不一致 | JobRegistry / JobTable | S1 |
| F02 | 操作已经选中，后续仍从广告或启用表按名称重复关联 kind、codec、IO | P2，跨模块结构问题 | NodeDirectory → Task → Execution → PluginRuntime | S2 |
| F03 | 同一执行绑定分别存于任务树、运行附件、Call 或 LocalTask，使用时重新拼装 | P2，所有权不清与重复状态 | TaskCoordinator / NodeExecutionService | S2 |
| F04 | Task 进度在查询时复制进 Job，Job 展示阶段又写进同一 progress.stage | P2，查询副作用与语义混用 | JobService / JobTable | S1 |
| F05 | 共享 RuntimeAdmission 已接纳，Workflow 再按同一会话/持有输入总额作容量决策 | P2，重复决策 | WorkflowRuntime / RuntimeAdmission | S3 |
| F06 | 直连与中转子流分别解析同一 SelectedOperation 响应、建立同一合同 | P2，规则双份实现 | TaskInvocationClient / TaskStream | S3 |
| F07 | 一次启动在 FLAGS、公共选项、插件专属配置之间反复补全，多次打开同一 YAML | P2，输入快照与规则分散 | PlatformMain / FastAcousticMain / 公共读取 | S4 |
| F08 | 操作在两份 JSON 与操作行中重复投影，实际 active 容量未完整落库 | P2，投影冗余与事实缺失 | RuntimeDb / 部署只读消费者 | S5 |

F02/F03 必须作为同一次完整执行链迁移验收；不能只改变目录返回值，再让各下游继续回查补洞。F01/F04 共用 Job 状态模型，但修复 F01 不等待其他模块整改。

## 3. 逐项证据与目标设计

### F01：Job 发布阶段应保存已经获得的完成事实

**证据。** [JobRecord](../../src/platform/job/JobTypes.h#L59) 将状态、可选结果、可选执行码、失败阶段/说明/诊断、外部码和 executionMayContinue 分开存放；[JobRegistry::CompleteTask](../../src/platform/job/JobRegistry.cpp#L118) 又把 TaskOutcome 拆成 TaskReport、可选元数据和 stage 平行维护。[JobTable::CompleteJob](../../src/platform/job/JobTable.cpp#L135) 必须再次拒绝“成功但没有结果元数据”等组合。

更明确的问题在 [BeginCompletion](../../src/platform/job/JobTable.cpp#L80)：只把表内状态设为 Publishing，完成报告仍在 Registry 的局部变量中。[CancelJob 第 186 行](../../src/platform/job/JobTable.cpp#L186) 以“不是 Pending”推断 executionMayContinue；[Sweep 第 217 行](../../src/platform/job/JobTable.cpp#L217) 则以“是 Running”推断。同为 Publishing，前者为 true，后者为 false。静态路径上，若已收到 MayContinue 失败、进入 Publishing 后被期限清扫抢先终结，该已知事实可能被覆盖；本次未通过动态调度复现。

**目标。** JobRegistry 维护结果发布事务，JobTable 维护合法阶段和终态，均留在 Job 模块。用互斥的阶段/结果分支表达合法组合，而非继续增加 bool：

- 待派发、运行中：维护各自已知的派发事实；未知执行不能解释为已退出。
- 发布中：原子登记无正文的完成证据，再执行锁外文件操作。成功交付摘要和失败事实使用已有 TaskReport/ExecutionFailure 的含义，不另造一套执行状态枚举。
- 成功终态：必须有 JobResultMetadata，包括编码、长度、回执和保留期限。
- 失败终态：拥有 ExecutionFailure、说明和 JobFailureStage；不带成功结果。超时/取消展示状态从相应失败分支推导。

BeginCompletion 的输入应包含完成证据；CompleteJob 接收一个完整发布结果和显式时间点，不再接收能相互矛盾的 status、optional metadata、stage 三组平行输入。具体值类型优先放在现有 JobTypes/JobTable 附近，不上移 contracts。

取消、停止和超时统一使用“当前派发事实 + 已收到的完成证据”作终结决策；不得只从展示阶段猜测，也不得把已收到业务结果当成 Drained 证明。阻塞文件操作后的期限/取消复核、迟到提交拒绝和结果清理保留。成功后的 TTL 影响可下载性，不改写已成功的业务结论；读取租约继续独立保活文件。

**验收。** 扩展 [JobTableTest](../../test/platform/job/unit/JobTableTest.cpp) 和 [JobRegistryTest](../../test/platform/job/unit/JobRegistryTest.cpp)：发布中已知 MayContinue/NotStarted、取消与清扫、写文件受阻时期限到达、重复完成、晚到成功、成功必需元数据、TTL 与既有读取租约。核心断言是已知执行事实不被新终结原因抹去，成功只能发布一次，真实执行信用不因 Job 终态提前归还。

### F02：所选操作应沿本进程可信调用链完整交付

**证据。** 当前 EnabledOperation 已经是完整行，问题发生在后续边界又丢弃该行：

| 边界或消费者 | 当前重复关联 |
|---|---|
| [NodeDirectory](../../src/platform/node/NodeDirectory.cpp#L251) | Supports 与 FindOperation 分别读取同一操作的能力和种类 |
| [PluginCatalog::Reserve](../../src/platform/execution/PluginCatalog.cpp#L230) | 已选定准确实例，返回值仍主要携带完整 advertisement |
| [TaskCoordinator](../../src/platform/task/TaskCoordinator.cpp#L930) / [子预留路径](../../src/platform/task/TaskCoordinator.cpp#L1080) | 从已绑定/预留目标广告再 FindOperation |
| [NodeExecutionClient](../../src/platform/task/NodeExecutionClient.cpp#L338) | 再查操作，构造根流合同 |
| [NodeExecutionService](../../src/platform/execution/NodeExecutionService.cpp#L922) | 预留后再查；LocalTask 构造及建流分别再取结果额度，见第 176、1233 行 |
| [PluginRuntime::PrepareRequest](../../src/plugins/framework/execution/PluginRuntime.cpp#L285) | 已得到完整 EnabledOperation，但准备任务没有把该合同交给后续消费者 |
| [PluginTaskDelivery](../../src/plugins/framework/delivery/PluginTaskDelivery.cpp#L421) | PrepareTask 成功后，仍从配置再查操作来建立流合同 |
| [ComputeRuntime](../../src/plugins/framework/execution/ComputeRuntime.cpp#L217) / [WorkflowRuntime](../../src/plugins/framework/execution/WorkflowRuntime.cpp#L949) | 机制持有整张启用表，再按名称取单任务额度，并保留全局默认额度路径 |

广告和配置当前不可变，不能据此声称操作已经漂移；确定的问题是接口没有传递已经完成的决策，关联规则散落在多层。

**目标。** 原始目录/配置继续保存完整操作集合。每个可信选择或接纳边界解析一次，已有返回值保留所选完整行，后续按任务直接使用：

1. NodeDispatchTarget、PluginTarget 调整为“准确实例/端点 + 发布身份 + 所选 EnabledOperation”，保留原代次信用所需身份。执行消费者不再依赖整个 advertisement；目录展示仍可使用完整广告。
2. 根调用准备阶段尚未预留具体实例，保留 RootSelection 的冻结发布与准入约束，不把它伪装成已经取得实例预算。实际预留后核对根已冻结约束，再生成完整绑定。
3. Task 与执行节点在接纳记录中保存所选合同；流合同、编码和固定 IO 从该记录投影。传输投影可以只带所需字段，但必须由完整来源一次构造。
4. 插件独立校验来自网络的 assignment，并按自己的有效实例配置选定 EnabledOperation。PluginRuntime 的已有 Request/Task 保存该行；准备任务提供只读接收合同，Delivery 不回查 Runtime 配置。
5. Compute/Workflow 接收本任务的已接纳合同和生命周期预算，不再接收整张操作表用于查找，也不再用全局默认值修补缺失操作。独立机制测试须提供完整、有效的任务输入。

“一次解析”按**信任边界**计算：控制端、执行节点、插件各自依据本地权威核对一次，不意味着网络发送者替接收者决定额度。不向 v12 增加可被直接信任的内部 IO 字段，不序列化跨进程 steady_clock 时间点；接收端继续从剩余时间收紧自己的绝对期限。

准备任务只冻结合同并预留会话/输入，不能提前授予执行权。完整正文接管后才对同一任务 Claim；授权等待返回后继续复核取消与期限，随后进入机制。不能将 Claim 搬到 prepared 对象构造阶段，也不能以合同已冻结为由删除执行前复核。

优先扩展现有类型，复用 EnabledOperation、ExecutionAssignment，不建立全局 OperationRegistry、统一 ExecutionContext 或一串仅转发的解析类。结果接收额度属于该子操作，父最终结果额度不能限制独立子结果。

**验收。** 同一插件两个操作设置不同 kind/编码/IO，覆盖禁用和未知操作、同版多 profile、精确 UUID 不降级、预留后目录替换、请求体接收期间停止/取消、超大结果及父小结果/子大结果。检查实际根/子、本地/远端与 Compute/Workflow 路径，不能只让值类型单测通过。

### F03：绑定保留一份，生命周期附件保留各自职责

**证据。** 控制端 [TaskTree::TaskNode](../../src/platform/task/TaskTree.h#L93) 保存身份、操作、期限和可选 destination；[TaskCoordinator::Root::Binding](../../src/platform/task/TaskCoordinator.cpp#L144) 保存 target/taskId；[Call](../../src/platform/task/TaskCoordinator.cpp#L319) 再存 taskId/target/boundMetadata/deadline。[BindCall](../../src/platform/task/TaskCoordinator.cpp#L466) 维护树和 destinations 的同步及回滚；[ConfirmTaskBinding](../../src/platform/task/TaskCoordinator.cpp#L794) 和 [子任务准备](../../src/platform/task/TaskCoordinator.cpp#L975) 则重新关联两处记录。

执行节点 [LocalTask](../../src/platform/execution/NodeExecutionService.cpp#L176) 将 assignment 拆为多项身份和选择字段，[Call](../../src/platform/execution/NodeExecutionService.cpp#L823) 又保存完整 metadata；[ResolveCaller](../../src/platform/execution/NodeExecutionService.cpp#L1038) 和 [QueryTask](../../src/platform/execution/NodeExecutionService.cpp#L1384) 逐字段拼回。本次未发现这些副本已产生具体错绑，控制端当前也用同一外围锁维护一致性。

**目标。** 每个状态所有者内部只有一份不可变绑定描述：既有 ExecutionAssignment 和所选操作。TaskTree 的节点以未绑定/已绑定分支表达一次绑定转换；运行附件引用已绑定描述，管理信用、取消端口、Call 借用、进度及退出事实。绑定转换与附件安装在同一同步边界提交，失败不留下半绑定状态。

绑定身份和所选操作冻结，本地有效期限由所属请求维护，授权/握手后仍可单调收紧。树的逻辑期限是调用上界，不能与收紧后的请求有效期限混称为同一字段；每份值的含义须明确，不能保留两份可独立变化的有效期限，也不能因描述不可变而忽略 Claim 返回的更短期限。

树的关系/授权规则和运行附件不合并为一个巨大状态机。已绑定节点不再另存一套可独立变化的 release/operation/destination；从原未绑定意图转换时核对一致性。节点查找、根定位和运行附件索引可以保留，键只定位记录，不能再充当另一份“是否已绑定”权威。

执行节点同理：LocalTask 拥有已接纳的不可变描述，Call 共享该描述的必要寿命；Query/ResolveCaller 返回其投影，停止与确认状态留在 LocalTask 账本。插件 Request 也拥有本地接纳事实，不能跨进程共享可变对象。

纯绑定值不拥有正文、Channel、permit 或锁。不能为了复用 BoundExecution 将 transport/payload 依赖引入 TaskTree 值目标；正文仍由现有拥有型请求按移动语义交付。异步共享确有保活需要时才使用 shared_ptr<const ...>，锁内短借用使用引用，不把所有值改为共享堆对象。

绑定提交后地址保持稳定，附件借用先于节点寿命结束。现有 [Call 析构](../../src/platform/task/TaskCoordinator.cpp#L347) 可以触发整树回收，[退役路径](../../src/platform/task/TaskCoordinator.cpp#L262) 通过移动字符串、复用索引节点避免分配。RetiredExit 继续是有界派生历史摘要，不保留整树、Call 或信用；需要的存储在允许失败的绑定阶段准备，退出时无抛转移。不能因描述改为 const 就在析构中新增字符串复制/节点分配；“绑定一份”不禁止必要的冻结历史摘要。

**验收。** 绑定失败回滚、取消重入、Claim 前后取消及期限收紧、子调用阻塞后父关闭、旧实例迟到退出、新控制代次、同任务重复请求、原授权查询恢复。QueryTask 读取同一冻结 assignment；ResolveCaller 等子集投影不再从平行可写字段重建源绑定。取消仍覆盖逻辑关闭但未实际退出的全部目标，原代次信用只归还一次；最后 Call 析构触发退役时不新增分配，迟到 ACK 和有界回执窗口继续有效。

### F04：进度查询不负责更新 Job 权威状态

**证据。** TaskCoordinator 的 Binding 已保存并更新进度；[JobRecord](../../src/platform/job/JobTypes.h#L77) 另存一份。[JobService::GetJob](../../src/platform/job/JobService.cpp#L412) 在查询中执行 RootProgress → UpdateProgress → FindJob；[WaitForCompletion](../../src/platform/job/JobService.cpp#L423) 直接读 Registry，观察路径不同。[JobTable](../../src/platform/job/JobTable.cpp#L64) 又把 Publishing/Complete 等 Job 阶段写进 progress.stage，并按字符串保护。

当前 HTTP v4 没有公开 Job 进度查询入口，本次也未找到其他生产路径调用 GetJob；不将此项描述为已发生的 HTTP 进度错误。

**目标。** Task 是执行进度唯一维护者，Job 维护生命周期与结果。先确认 GetJob 的实际保留用途：无消费者的内部接口可以删除；确有查询需求时，提供只读观察值，组合 Job 阶段和执行进度，不在查询中回写。二者不是同一字段，也不承诺跨两个服务锁的全局原子快照。

如果现行或新增明确需求要求任务回收后保留最后进度，由现有单向 Task→Job 完成通知携带一次最终进度，在 Job 终结时冻结；不能把最后一次查询时间当作冻结时机。这里是运行时回调方向，编译依赖仍保持 Job→Task；优先扩充所属模块的根完成回调，不为 Job 的观察需求无条件给公共 TaskOutcome 增加字段。不新增双向依赖、进度同步线程或通用事件总线。F01 的终态更新不再改写执行进度字符串。

**验收。** 查询无写入副作用；根/子进度不串写；重复/迟到报告不倒退；不查询也能保存明确要求的最终观察；Task 回收后 Job 生命周期和结果仍正确。若删除无用查询接口，则编译其全部消费者并保留现有公开行为。

### F05：共享会话与持有输入总额只由 RuntimeAdmission 决策

**证据。** [RuntimeAdmission](../../src/plugins/framework/execution/RuntimeAdmission.cpp#L25) 已维护实例 session/input 容量。[Workflow InputReservation::Extend](../../src/plugins/framework/execution/WorkflowRuntime.cpp#L448) 先 AcquireInputs，再按 snapshot.inputSize 与同一上限检查；[会话接纳](../../src/plugins/framework/execution/WorkflowRuntime.cpp#L969) 已接收 prepared lease 或 AcquireSession，又按本地 maxLiveSessions/maxRetainedInputSize 检查。[PluginRuntime](../../src/plugins/framework/execution/PluginRuntime.cpp#L144) 向两处注入相同预算。

**目标。** RuntimeAdmission 是共享会话数与持有输入总字节的唯一决策者；Workflow 的输入/session 本地计数仅表达本机制持有量、统计与排空，不再按同一总额拒绝第二次。正式接纳接管原 prepared lease，文件到内存副本仍按实际增量申请；独立机制消费者也显式提供相同准入对象，不保留绕开正式政策的默认路径。

保留 Workflow 自己的停止检查和局部排空条件。共享使用量归零不能证明本机制退出：零字节捕获、完成捕获、报告和传输尾部仍可能存活。删除重复容量判断不等于删除这些计数或把 RuntimeDrain 换成 admission==0。

RuntimeActivity 继续维护 Compute/Workflow 共用的实际业务活动槽；Compute 队列、单集合/子调用窗口、文件缓存和流发送额度也各有资源维度，不归并到 RuntimeAdmission。此次仅删除对同一会话/输入总额的重复决策。

**验收。** Compute/Workflow 混用共享额度、准备未执行即释放、文件副本增量、惰性窗口失败回滚、子捕获晚于父结果、零字节尾部、停止期限。断言无重复计费、无超接纳，并验证额度恢复和真实排空是两个独立结论。

### F06：子流握手的值规则只有一个实现

**证据。** [TaskInvocationClient::OpenChildStream](../../src/transport/TaskInvocationClient.cpp#L429) 和 [TaskStream 的异步握手处理](../../src/transport/TaskStream.cpp#L1530) 分别解析 SelectedOperation，关联发布/操作、编码、实例、结果额度和剩余期限，再构造 TaskStreamContract。[StreamContract](../../src/transport/TaskStream.cpp#L196) 还必须维护绑定匹配、精确重绑与原子快照；是否仍处于可提交的握手阶段，由 Session 在第 1550 行附近的阶段锁内检查。这些状态仍属于流本身。

**目标。** 在已有 ExecutionCodec 中集中“响应解码 + 与原请求关联 + 生成候选合同”的纯规则。两条通信路径调用同一入口；显式接收原请求和采样时间，遵守最多 5 个参数，不在纯规则内部采样时钟。TaskStream 在自身锁内核对当前会话仍允许提交，然后冻结候选；异步回调到达后的停止/重绑定复核保留。

不创建新的 HandshakeManager/Adapter，不把流状态搬进 Codec，不删网络校验。父调用的最终输出上限不参与子结果额度归一化，远端返回的期限只能收紧原期限。

**验收。** 将同一非法响应矩阵用于直连和中转真实消费者：错 release/operation/编码/UUID、缺失或零额度、零期限/过大期限/晚到握手、重复冻结、跨流重绑定，以及较大合法子结果。既验证纯规则，也验证一次完成权和流状态提交。

### F07：一次启动从同一输入快照派生完整配置

**证据。** [ApplyPluginProcessConfig](../../src/plugins/framework/application/PluginProcessMain.cpp#L20) 打开 YAML 并修改调用方 FLAGS 值；[ReadPluginProcessOptions](../../src/plugins/framework/application/PluginProcessOptions.cpp#L20) 从另一 reader 读取公共选项；[FastAcousticMain](../../src/plugins/FastAcoustic/FastAcousticMain.cpp#L105) 再读取专属配置，其 ReadConfiguration 第 53 行又打开一次路径。[PlatformMain](../../src/platform/application/PlatformMain.cpp#L25) 通过 LoadPlatformOptions(path) 加载后，第 28 行重新打开同一文件加载日志；[现有重载](../../src/platform/application/PlatformConfig.cpp#L195) 已支持共享 reader。

基线 ModelMain 也有多次 YAML 读取；交付复查时，并行改动已移除该 YAML/config/describe_config 路径，改为 CLI 启动。因此不再把它列为当前多读 YAML 的整改位置，不要求恢复旧接口；S4 对 Model 只核对届时真实 CLI 及完整启动值的消费。

确定的问题是同次启动的组装责任分散；配置文件在多次读取之间被替换可能产生混合快照，是静态可见风险，本次未动态注入。

**目标。** 使用 YAML 的具体 Main 先确定当前支持的启动/描述/校验动作及 CLI 混用政策，打开一次 YamlReader；公共选项、日志/身份库和具体插件参数都从该快照派生。产出具体进程所需的完整启动值，然后进入 PluginHostApp 或 PlatformApp；后续不重新读路径、不通过修改全局 FLAGS 补全输入。纯 CLI 的 Model 路径直接解析完整输入，不为了统一形式增加 YAML 层。

公共读取函数继续接收 reader；具体插件配置留在 FastAcoustic/Model，Platform 配置留在 application。需要完整启动值时放在所属具体程序的现有配置区域，不新增万能 PluginApplication、统一参数字典、Factory 层或只转发的壳。allowedThreads 的运行预算与求解池物理容量是不同保障，不因二者有关联就删去其中之一。

**验收。** 保留 CLI 默认值、显式覆盖/拒绝混用、配置错误分类及现有诊断字段；原本可无部署配置运行的 inspect/verify 不得新增服务端点要求，提供 config 时仍沿用当前校验政策。测试先建立 reader 快照，再确定性修改源文件，验证各公共/专属解析结果仍来自原快照；结合三个实际 Main 的模式回归核对没有再次按路径加载。不引入仅为统计读取次数的生产抽象，不依赖并发替换的抖动时序。验证 solver_threads、Model 路径/身份、日志和服务启动使用同一已解析输入，失败不启动部分资源。

### F08：运维投影从一个完整操作来源派生，明确发布与实际容量

**证据。** [RuntimeDb Schema](../../src/platform/projection/RuntimeDb.cpp#L53) 同时保存 operations_json、enabled_operations_json 和 operation_runtime；[操作行写入](../../src/platform/projection/RuntimeDb.cpp#L339) 再按名称关联，行内已包含 kind/编码/启用状态/实际 IO；[两份 JSON 写入](../../src/platform/projection/RuntimeDb.cpp#L375) 另走各自循环。

另一个独立事实缺口在 [实例插入](../../src/platform/projection/RuntimeDb.cpp#L392)：max_running 写入 publishedLimits.maxActiveExecutions，没有另存 advertisement.maxActiveExecutions 的实际值。**不能直接认定该 SQL 字段写错**：现有 v10 字段原义不能因同名 v12 字段代表实际值而被重新解释。正确问题是发布与实际容量没有同时、清楚地投影。

[部署只读消费者](../../scripts/deploy/process_control.py) 的 runtime_rows 同时读取插件行、操作行和 JSON，再组合当前配置。当前列表渲染只使用身份等字段，本次没有发现其把 max_running 错标为实际并发的证据。交付时的并行改动中复查了该读取函数和投影发布渲染，此项依据仍保留。

**目标。** NodeProjection 仍单向读取权威目录的完整快照。投影内先建立完整操作行来源，再写入 operation_runtime；兼容 JSON 从同一来源派生，不维护三份独立业务转换。禁用操作仍保留发布合同，不虚构其实际 IO；格式明确表达缺失。

容量显式区分 published 与 effective。v12 不包含的实际队列配置标记为未知，不能拿发布上限充当实例实际值。两步交付：先保持 v10 外形和字段原义，收敛内部生成及只读消费；再以独立 Schema 版本（下一版拟为 11）增加明确的 published/effective 列并移除无消费者的旧表示。第二步须同时完成 writer、路径/marker、受管重建规则、CLI、测试和文档，不能只修改 SQL。

新格式仅允许按既有策略重建明确识别的受管投影；未知 DB、缺失/冲突 marker 和静态身份库均保留不动。旧 CLI 与新 Schema 的支持关系写明；不默默改变 max_running 原义，也不把 runtime DB 升格为调度权威。

**验收。** 发布 active=8、实际 active=2 两者可区分；同版多 profile；禁用操作合同保留；无队列实际值显示未知；一次完整快照事务、写入/序列化失败保留旧完整快照、未知数据库不修改、投影失败不影响登记/执行。覆盖 RuntimeDbTest 与实际只读脚本，不只验证新列存在。

## 4. 目标事实归属和协作关系

| 事实 | 唯一维护位置 | 对其他对象的交付方式 |
|---|---|---|
| 发布支持的全部操作、发布上限 | 具体 Plugin 发布属性；目录持有校验后快照 | 稳定发布合同/登记投影，不直接驱动执行账本 |
| 实例有效操作与共享预算 | PluginInstanceConfiguration.execution | 接纳时选定 EnabledOperation；运行期间不回读部署输入 |
| 控制端精确选择与信用 | NodeDirectory/所属预留账本 | 完整 NodeDispatchTarget；准确旧代次归还 |
| 执行节点精确插件预留 | PluginDirectory/PluginCatalog | 完整 PluginTarget；不让消费者回查广告 |
| 控制任务绑定与树关系 | TaskTree 已绑定节点；TaskCoordinator 维护同步边界 | 不可变绑定；运行附件引用，索引只定位 |
| 执行节点已接纳描述 | NodeExecutionService 的 LocalTask | Call 保活同一描述；查询返回投影 |
| 插件接纳后的本次合同 | PluginRuntime 的 Request/Task | Delivery 接收合同、Compute/Workflow 任务约束 |
| 共享会话与持有输入总额 | RuntimeAdmission | RAII 会话/字节租约；机制局部计数不再作同预算决策 |
| 实际业务活动容量 | RuntimeActivity | Compute/Workflow 共用活动槽；等待子调用时按原规则让出/重取 |
| Job 阶段、完成证据和终态 | JobTable；JobRegistry 管发布事务 | 完整终态值；存储正文和读取权仍属结果存储 |
| 执行进度 | TaskCoordinator 对应任务记录 | 只读观察；有明确需求时终结一次冻结最后进度 |
| 子流握手值规则 / 流会话状态 | ExecutionCodec / TaskStream 各司其职 | 纯候选合同 → 会话锁内提交 |
| 一次启动输入 | 具体 Main 的解析结果 | 同一 reader 快照派生，随后装配 |
| 运维数据库 | NodeProjection → RuntimeDb 单向投影 | 只读查询；不反向参与路由或准入 |

```mermaid
flowchart LR
    Client["Client / HTTP v4"] --> Job["JobService / JobRegistry<br/>请求、发布事务、结果读取"]
    Job --> Task["TaskCoordinator / TaskTree<br/>完整绑定、关系与调用权限"]
    Directory["NodeDirectory<br/>准确实例 + 所选操作"] --> Task
    Task --> Exec["NodeExecutionService<br/>本地接纳描述 + 独立退出账本"]
    Catalog["PluginDirectory<br/>准确插件预留 + 所选操作"] --> Exec
    Exec -->|"v12 assignment；插件独立校验"| Plugin["PluginRuntime Request/Task<br/>本实例已接纳合同"]
    Plugin --> Mechanism["Compute / Workflow<br/>消费本任务约束"]
    Mechanism -->|"业务结果"| Plugin
    Plugin -->|"沿既有通信返回"| Exec
    Exec --> Task
    Task --> Job
    Job -->|"结果与读取租约"| Client
    Admission["RuntimeAdmission<br/>共享会话与持有输入总额"] --> Plugin
    Admission --> Mechanism
    Activity["RuntimeActivity<br/>共享业务活动槽"] --> Mechanism
    Directory -.-> Projection["RuntimeDb<br/>单向运维投影"]
```

图表示职责和信息方向，不新增跨进程直连：结果沿既有任务通信链返回 Job，退出/排空/ACK 保持原链路。combined 仍组合正式控制/执行组件并本地派发，control/execution 分离角色继续使用 v12。

### 目录归属：在现有模块内收敛，不再另建框架层

```text
src/
├── contracts/
│   ├── PluginRegistration.h          复用 EnabledOperation，不新增按名称关联的并行 DTO
│   └── ExecutionCall.h               复用 ExecutionAssignment/Binding，保持纯值
├── platform/
│   ├── job/                          Job 合法阶段、完整终态、发布事务和只读观察
│   ├── task/                         树内一次绑定、运行附件、准确任务通信
│   ├── node/                         完整控制预留结果；目录与合法索引继续保留
│   ├── execution/                    完整插件预留和本地接纳描述
│   ├── projection/                   单一投影来源与显式 Schema 兼容
│   ├── api/                          只消费业务结果并适配 HTTP
│   └── application/                  同快照配置、装配及代次启停
├── plugins/
│   ├── framework/
│   │   ├── api/                      现有作者实体/能力接口
│   │   ├── application/              公共配置读取、Host/Generation 装配
│   │   ├── execution/                已接纳任务合同、共享准入、内部执行机制
│   │   └── delivery/                 已准备合同到流的适配，不再重查配置
│   ├── FastAcoustic/                 专属配置与算法资源
│   └── model/                        专属配置、模型信息与动态库资源
├── transport/
│   ├── ExecutionCodec.h/.cpp         公共握手候选解码/关联规则
│   ├── TaskStream.cpp                会话状态、冻结提交和真实传输尾部
│   └── TaskInvocationClient.cpp      通信调用并复用同一值规则
└── infra/                            存储、载荷、日志等原有独立职责
scripts/deploy/                       配置/安装/进程控制，消费版本明确的只读投影
test/                                在现有所属模块扩充行为回归
```

上述是目标职责说明，不是目录搬迁清单。默认修改已有文件；只有一个值确有独立多处消费者、需要单独头文件时才在所属模块新增。共享到 contracts 的前提是 Platform 与插件确实共同使用；Task 内部附件、Job 终态和 Host 启动值不因此上移。

## 5. 应保留与暂不扩大的结构

| 结构 | 保留原因 / 本轮边界 |
|---|---|
| 完整 PluginContract 与启用子集；发布上限与实例实际预算 | 分别表达可支持能力与部署选择，不能合并成一张含糊能力表；消费已选结果时才应消除回查 |
| 目录主记录、release 路由索引、taskRoots、期限/终态索引 | 可由权威记录重建的访问索引；不是第二份业务权威 |
| retired 在途信用与 replaced UUID 隔离集合 | 旧执行尚占信用，与旧实例永不复用是不同事实；归零不能删掉身份隔离 |
| Returned/Drained、逻辑关闭、授权、结果报告、确认、通信尾部 | 生命周期不同；完成通知不能授予提前回收资源的权利 |
| FileStore 单文件状态、全局资源账本和读取租约 | 资源维度与使用期不同，当前在同步/RAII 边界内维护；不能因计数相似而合成一个状态 |
| 安装 manifest、持久化启用意图、可用组件、watchdog 期望与实际 PID 身份 | 安装、用户选择、运行事实不同；CLI 展示时组合不是重复权威证据 |
| 静态身份库的发布/身份关联、Model externalVersion/runtimeVersion | 规范化身份查询和不同来源版本信息有明确含义，不列为合表整改 |
| NodeDirectory 内部多级查找 | 可在局部选择逻辑中随 F02 简化；暂不增加另一套全局目录索引或调度中心 |

不把多继承、文件长、表多、optional 多本身作为问题证据；每项改动都须说明其取消了哪次重复决策或哪组非法状态。

## 6. 可执行阶段、依赖与退出条件

实施目标是让一项完整业务行为拥有清楚的事实来源，保留现有业务能力。非目标：数值算法调整、新依赖、C++20、目录整体改名、部署/发布、未授权提交。开始实施前重新读取工作区和本计划基线差异，不能覆盖后续用户改动。

| 阶段 | 范围与完整交付 | 依赖、主要风险 | 阶段退出条件 |
|---|---|---|---|
| S0 基线与设计冻结 | 固定本表中的事实所有者、接口方向及回归矩阵；确认现存查询/SQL 消费者，记录待保留行为 | 本报告完成静态基线；实施时须重新核对源码漂移 | 每一事实只有一个维护入口；没有先搬文件或增加通用 Context 的子任务 |
| S1 Job 完成与观察 | F01/F04，连同 Registry、Service、HTTP 消费者及测试一起迁移 | 独立于执行链迁移；最高风险是抹去 MayContinue、误判成功或提前清理结果 | 同一完成证据下取消/停止/超时统一保留执行事实，各自错误码与失败阶段保持原义；终态完整；读取无写入；正文与读取权正确 |
| S2 完整选择与绑定 | F02/F03：Node/Catalog → Task → 执行节点 → PluginRuntime → Delivery/机制，同时迁移生产调用者和夹具 | 冻结 EnabledOperation/Assignment 用法后按文件边界协作；风险是精确实例、旧信用和期限语义回退 | 所列消费者不再 FindOperation 补全已选合同，不从平行字段重建源 assignment；真实根/子与四种拓扑通过，无临时双维护接口 |
| S3 单一规则与准入 | F05/F06，完成共享容量租约交接与两个握手消费者迁移 | 可先写 F06 共同规则；最终在 S2 新任务合同上验收。风险是删除必要停止复核或局部 drain | 一份握手规则覆盖两路径；共享会话/持有输入总额不重复决策；其他预算与零字节/捕获排空边界保留 |
| S4 同快照启动 | F07，两个 YAML 入口整改，并验证三个正式程序各自现行模式、公共和专属配置 | 可与 S1/S2 分文件并行；以并行改动结束后的 CLI 为准，风险是覆盖其设计、改变配置诊断或启动副作用 | 同次输入派生完整启动值；实际保留模式及错误合同通过，无新增转发宿主壳，不恢复已移除 Model YAML |
| S5 投影与格式交付 | F08a 先收敛 v10 内部来源；F08b 再完成下一 Schema writer/reader/marker/路径/文档 | 不依赖业务状态迁移，可独立实施；格式切换须单独完整验收，不能在其他阶段顺带改字段原义 | 发布与实际容量可辨，未知值保留未知；受管重建与未知 DB 保护、旧新工具支持关系都有验证 |
| S6 统一验收与文档 | 核对所有生产入口、依赖目标、生命周期、现行 architecture/reference/模块 README，记录实际证据 | 所有改变行为的阶段完成后执行；风险是用局部或历史通过代替整体结果 | 下列兼容与验收门槛全部达到，遗留项有明确范围；不留新旧权威同时维护 |

S2 可有多个开发步骤，但在完整链路迁移、消费者编译和行为验证完成前，阶段状态保持未完成。任何兼容桥只能在同阶段内部短暂存在，不能将“下游自行回查”当作已交付设计。

并行边界：S1 负责 job/api 及相关测试；S2 负责 node/task/execution/contracts/framework 执行/交付和对应测试；S4 负责 Main/application 配置；S5 负责 projection/只读部署消费者。共同公共头、CMake、现行架构和最终验收由同一负责人协调，避免并发改写。S3 的执行文件与 S2 重叠，不能同时修改。

### 接口与兼容性门槛

- HTTP v4、公共 RPC v12、Model ABI、BTL1、原始业务正文保持兼容；内部 C++ 接口可以完整迁移，不要求保留旧 DTO 别名。
- S1—S4 不改变 SQLite 格式。S5b 是显式版本迁移，不能把它伪装成不改变持久化合同的内部整理；不触碰静态 plugin.db。
- 时间传递继续只收紧原期限，授权丢失只查询同一任务，不重新执行；旧实例迟到回调不能改变新实例。
- 锁内只提交本所有者的事实，回调锁外执行；不能为了合表把目录、文件 IO、网络等待和整个任务树置于同一大锁。
- 不增加进程间实现链接，不让值目标依赖传输/同步实现，不引入新依赖或关闭告警。

## 7. 验证矩阵与交付证据

下列是**实施时要执行的命令/范围**，本次审查没有执行这些验证。先运行阶段所需的最小完整行为集合；最终因涉及公共接口、生命周期和多模块消费者，执行 Debug/Release 全量。选择结果为空、消费者未编译或日志带阻断错误均不能算通过。

| 阶段 | 必需行为验证 | 现有承载位置 |
|---|---|---|
| S1 | 发布/取消/期限竞争、完整终态、事实保留、存储失败/TTL/读取租约、查询副作用 | JobTableTest、JobRegistryTest、JobService/HTTP 集成及 Task 完成通知消费者 |
| S2 | 不同操作 IO/kind/编码、精确实例、旧代信用、根/子、绑定回滚、取消/Claim、授权恢复、超大结果 | TaskCoordinatorTest、NodeDirectory/PluginDirectory、NodeExecutionServiceTest、PluginRuntimeTest、真实流与 nested 拓扑 |
| S3 | 两种机制共用 session/input、文件副本和捕获寿命、停止期限、两个子握手路径同一非法矩阵 | ComputeRuntimeTest、WorkflowRuntimeTest、DirectDeliveryStreamTest、TaskStreamTest、Host 生命周期 |
| S4 | 启动快照、CLI 混用/默认值/诊断、描述/校验/服务动作、初始化失败回滚 | Platform 配置、正式 Model CLI、FastAcoustic CLI 与 Host 测试 |
| S5 | 完整快照/事务回滚、published/effective、禁用项、未知值、受管格式迁移与只读消费 | RuntimeDbTest、NodeProjection 测试、test_deployment_control.py 等实际部署消费者 |

正式入口示例（在仓库根、已配置构建环境中执行；并行度按环境能力选择）：

```bash
DCP_BUILD_JOBS=3 ./scripts/build.sh debug
DCP_BUILD_JOBS=3 python3 scripts/run_tests.py debug --suite platform --suite plugin_framework --suite transport --suite contracts -- --parallel 3
DCP_BUILD_JOBS=3 python3 scripts/run_tests.py debug --suite model --suite fast_acoustic --suite scripts -- --parallel 3
```

阶段内可以用 `--regex` 进一步缩小集合，但须先核对实际选中清单及受影响消费者；头文件变化不能只重编实现目标。最终统一门槛：

```bash
DCP_BUILD_JOBS=3 ./scripts/build.sh debug
DCP_BUILD_JOBS=3 python3 scripts/run_tests.py debug --suite all -- --parallel 3
DCP_BUILD_JOBS=3 ./scripts/build.sh release
DCP_BUILD_JOBS=3 python3 scripts/run_tests.py release --suite all -- --parallel 3
python3 scripts/ci/check-target-dependencies.py --build-dir build/debug
python3 scripts/ci/check-target-dependencies.py --build-dir build/release
git diff --check
```

对实际改动手写文件使用 `python3 scripts/verify.py format <文件...>`，对改动生产编译单元使用 `python3 scripts/verify.py tidy --mode debug <文件...>`；不扩大到全仓格式整改。S2/S3 涉及共享保活、停止和捕获，须在现有 Sanitizer 配置中重编相关消费者并执行定向 ASan/UBSan；若改变同步机制，再按具体风险增加 TSan，不默认声称第三方库已插桩或全并发已证明。

每阶段记录源码版本、实际命令、选中目标、消费者重编、退出码、初次失败/修复及未覆盖范围。发生后续影响结论的修改才复验，不能把不同源码下旧结果拼成当前通过。现行文档仅在实现后同步，方案中的目标状态不提前写成 architecture.md 的既成事实。

### 全部整改的完成条件

1. F01 的确定规则不一致消除，已知执行事实在发布竞争中保留；Job 合法结果通过类型/入口保证。
2. F02/F03 所列路径从完整选择/绑定记录消费；已接纳后没有业务上正常的“再找一次操作或用默认额度补洞”。信任边界校验和可变状态复核仍在。
3. 绑定索引只定位记录，不再要求调用者关联多份权威；正文、结果、信用与异步捕获所有权可从局部接口解释。
4. 进度观察无写入；共享会话/持有输入准入不重复决策，活动槽、其他资源预算与各机制独立排空保留；两个子握手路径共享规则且各自状态提交正确。
5. 同次启动配置一致；运维数据的来源、版本、published/effective/unknown 含义明确，投影故障不影响业务。
6. 没有新旧双写权威、只转发的中间层、未迁移生产调用者或借整改引入的额外依赖；相关验证和现行文档同步完成。

## 8. 审查阶段交付与当时剩余工作

本次交付是有源码证据、目标归属、阶段依赖和验收矩阵的整改方案。F01 的规则差异已静态确认，其他列项为结构问题或事实缺失；没有把它们全部宣称为已复现缺陷。

S0 的审查基线已记录；S1—S6 尚未实施。实施应先补 F01 的行为回归并完成 S1，再整体推进 S2；S4/S5 可按文件边界独立展开。此报告不替代修改后的编译、运行、生命周期和协议兼容证据，也不构成部署、发布或提交记录。

### 交付时并行工作区的处理

审查中途出现非本任务产生的未提交改动，涉及 Model 包/身份解析与 CLI、静态目录生成、安装/部署脚本及相应测试。它们持续变化，本任务只读检查相关差异，不修改、不回退、不代为验收。不能把本任务“只新增文档”理解为当前整个工作区仍干净。

- F07：ModelMain 已移除 YAML 启动读取，已从当前问题证据中撤下；Platform/FastAcoustic 的同快照整改仍有原代码依据。
- F08：复查 process_control 的 runtime_rows 和投影发布渲染，仍使用 v10 行/JSON，仍未将 max_running 显示为实际并发；不能按旧行号直接修改新脚本。
- F01—F06 的核心 Job/Task/Node/Execution/Runtime/Transport 审查文件在该次复查中未见变化；上述结构结论仍对应基线。并行变更对完整行为的影响，须在实施开始时重新核对。

本方案新增文档的本地链接与格式单独校验；未对并行改动宣称构建、测试、格式或接口兼容通过。后续实施以新的工作区状态为起点，按本方案的事实归属和行为门槛重新确认范围，不照搬旧 Model CLI 假设。

## 9. 整改执行记录

用户已授权执行。起点 HEAD 为 d34f94a0，工作区存在前述 Model 身份/CLI、静态目录生成、部署和文档改动，
本轮在保留这些改动的基础上实施；未提交、推送、部署或发布。生产实现、调用者和必要测试一起迁移，不保留旧 DTO 双写接口。

| 阶段 | 实际实现 | 状态 |
|---|---|---|
| S1 / F01、F04 | JobRecord 私有互斥阶段；Publishing 保存完整无正文证据；取消/停止/Sweep/存储失败统一保留执行事实；成功必有完整摘要。删除 Job 进度副本及 UpdateProgress，GetJob 为 const 只读 | 已实施并验证 |
| S2 / F02、F03 | 两种预留目标携带完整 EnabledOperation；TaskTree 从待绑定意图一次转换为冻结 TaskExecutionBinding，Call/附件共享；执行端 AcceptedTask 与插件 Request 持有同源 assignment；机制接收 PluginExecutionTask，无整表和全局 IO 回退 | 已实施；最终两模式 11 项复验及 ASan/UBSan 通过 |
| S3 / F05、F06 | Workflow 不再重复裁决共享 session/input；局部统计/停止/排空保留。ReadSelectedOperation 为两种真实消费者提供共同规则，Session 仍独立在锁下提交 | 已实施；共享容量、准备不 Claim、双消费者非法线上合同回归已加入 |
| S4 / F07 | Platform/FastAcoustic 各使用一个 YAML 快照；删除只剩一个消费者的 ApplyPluginProcessConfig，CLI 取值留在 Main 边界，以局部完整输入交付，不改写 FLAGS。Model 保持并行整改后的 CLI-only 入口 | 已实施；快照、配置和正式 CLI 消费者包含在两模式全量中 |
| S5 / F08 | 直接交付独立运维格式 11，删除双份操作 JSON，只保存完整操作行；published/effective 分列，未报告队列/禁用 IO 为 NULL。新 reader 只读兼容 v10/v11，单事务读取快照；marker 按完整字节比较 | 已实施；未知库保护、NUL 标记、WAL 读快照、事务失败恢复回归已加入 |
| S6 | 统一构建/消费者、完整行为、依赖、格式/分析、定向 Sanitizer 与当前文档 | 已完成；实际命令、结果与边界见下表 |

S2 的绑定身份和操作冻结，期限仍按所属请求单调收紧；退役历史摘要在绑定前准备，析构回收仅移动。
PluginRuntime 的 Budget.binding 是机制拥有的输入投影，不再与 Request 内多套身份字段并行维护。
TaskExecution/公共 Proto 不新增传输字段，不让值目标重新链接 transport；准备合同不授予执行权。

本轮验证证据独立保存在 build/verification/fact-ownership-20261020，record.py 保存实际 argv、
起止时间、退出码、HEAD、工作区状态和执行前源码摘要。网络/进程检查使用独立网络命名空间、UID 1000、
全零 capabilities 和独立短 TMPDIR，不操作用户原有服务。

首轮 Debug 115/115、Release 115/115 均通过；Debug 随后对投影、目录、真实子握手和读取脚本四个消费者精确重编复验通过。
完整 assignment 的最后收口在全量选择之后发生，必须以各模式的 runtime-final 复验补充，不能宣称某次全量运行已经覆盖之后的源码。
ASan 初次辅助脚本误把脚本测试名当 CMake 目标，尚未编译即失败；已改为使用正式 DCP_BUILD_TARGETS 映射，不算作 Sanitizer 通过。
真实 writer/reader 探针首轮缺少 builtin 静态发布而失败；补用正式 inspect/register_release 建立临时目录后，
真实 Platform + FastAcoustic 登记 + process_control 的 v11 读取通过。没有据此修改生产登记规则。

### 最终验证与验收结论

| 实际命令/范围 | 最终结果 | 独立证据 |
|---|---|---|
| DCP_BUILD_JOBS=3 DCP_OFFLINE=1 bash scripts/build.sh debug / release；冻结后两模式同入口 -j1 完成正式程序重链接 | 两模式三个正式程序通过 | debug/release-production、debug/release-production-final 的 JSON/log |
| 官方 scripts/run_tests.py debug --suite all -- --parallel 3 | 115/115，含消费者构建 344.488 秒，CTest 245.05 秒 | debug-all |
| 官方 scripts/run_tests.py release --suite all -- --parallel 3，消费者构建 DCP_BUILD_JOBS=2 | 115/115，含消费者构建 333.220 秒，CTest 192.20 秒 | release-all |
| Debug 最终投影/目录/子握手/读取脚本四个消费者；Debug/Release 最后 Request 收口后的十一项完整链 | 4/4、11/11、11/11；全部通过且重编相关消费者 | debug-final-recheck、debug-runtime-final、release-runtime-final |
| ASan/UBSan 28 个准确消费者，包含四种 nested 拓扑；按 DCP_BUILD_TARGETS 重编 | 恢复中断构建后完成，28/28，CTest 19.43 秒 | asan-build-resume、asan-tests、asan-results.xml |
| 59 个本轮涉及手写 C++ 文件 LLVM18 格式；20 个变动生产 cpp 静态分析 | 退出 0；66 条唯一提示级诊断已分类，无阻断错误 | format、tidy-production、tidy-warnings.json |
| 两模式 check-target-dependencies.py --build-dir build/<mode> | 实际生产禁链、头依赖、独立测试链接及动态库检查通过 | dependencies-debug、dependencies-release |
| 真实 Platform/FastAcoustic + 正式静态发布登记 + Python 运维 reader | 最终程序 v11 writer/reader 联通通过，实际队列仍为 NULL | writer-reader-production-final |
| Python AST、git diff --check、10 个公共/内部 Proto 与 HEAD 字节对照、最终检查后源码漂移核对 | 通过；Proto 无改动，最终行为检查后代码未漂移 | source-closure.json |

Debug/Release 全量均各自取得一次 115/115，后续改动采用明确的消费者复验，不能把它们写成“一次最终源码全量直接通过”。
ASan 初次目标选择错误和中途消息中断日志均保留；只有恢复后的成功构建与实际 28 项运行计入结论。
真实联通探针最初漏登记 builtin 的夹具错误已保留，不改生产身份规则；最终使用正式 inspect/register_release，在临时静态库中登记。

静态分析提示分类：复杂度/函数规模 17 条，命名/冗余初始化/声明参数名 27 条，按值拥有/无效移动建议 20 条，
bthread 启动后 unique_ptr::release 的所有权交接提示 2 条。保持接口拥有与真实尾部语义；不为消除数字机械拆类，不增加抑制或关闭告警。
没有新增 Manager/统一 Context/转发壳；纯绑定值仍不拥有传输、锁或大正文。projection 也删除了无消费者的 JSON 依赖。

验证期间，并行 Model 任务提交了 498d99de（预置 SQL 目录并自动匹配模型身份），当前 HEAD 因此推进；本任务未创建提交。本轮最终源码摘要与通过检查时一致，工作区保留本轮整改变更。

本轮全部八组整改已形成完整行为与必要回归，现行 architecture/reference、所属模块 README、默认配置及部署读取说明已同步。
HTTP v4、公共 RPC v12、Model ABI、BTL1 业务合同保持；运维 Schema 11 是明确的独立格式变化，旧工具不能读取 v11，
新工具只读兼容 v10/v11。静态 plugin.db 保持 Schema 10。

边界：未执行 TSan、aarch64 实机、多机实网或性能/RSS 压测。ASan/UBSan 沿用现有
test/sanitizers/BrpcLeak.supp 的精确上游抑制，不新增抑制；第三方 Conan 库未重新插桩。
没有留下待迁移生产接口或已知本轮失败；额外环境覆盖不算已验证。未提交、推送、部署或发布。

## 10. 2026-10-21：架构与实现优化

### 目标、边界与证据

用户已授权实施本节方案，起点 HEAD 为 `23e6d167`，工作区干净。目标是集中同义失败政策、以拥有型资源
表达活动信用、同步返回准备结果，并由监督器完整维护部署恢复行为。保留现有模块和独立生命周期，
不引入通用 Manager、事务框架、依赖或新协议；HTTP v4、RPC v12、Model ABI、Schema 10/11 和业务正文保持。

| 编号 | 原问题与代码证据 | 修改后的维护入口 | 状态 |
|---|---|---|---|
| S1 | ExecutionPublication 把插件握手错误统一为 TransportFailure；Relay 适配器在领取完成权前运行政策 | 共用握手分类器；Source 完成权后分类；Relay::RejectHandshake 领取后返回规范化拒绝，迟到回复保留合法失败 | 完成 |
| S2a | RuntimeActivity::Enter/Leave 与 Compute/Workflow 的外部 bool 手工配对 | RuntimeActivity::Lease 独占信用；Compute 在 ReleaseRun 释放，Workflow 等待/恢复和 cleanup 分别持有 | 完成 |
| S2b | PluginRuntime 同步准备通过临时 TaskDone 写回共享 optional，再清空回调 | PrepareRequest 返回 optional<ExecutorOutcome> 失败候选；PrepareTask 单次 FailPreparation 共用结果转换和终态提交，真实 done 仅 Execute 安装 | 完成 |
| S3a | process_control 改写监督器维护快照并编排多次暂停、恢复、回滚 | Watchdog 三个具体业务维护入口；原文件事务继续由命令/组件模块提供 | 完成 |
| S3b | plugin_list 缺快照补 stopped/0/false/3，展示层再猜测并纠偏 | 查询组装直接表达 unknown/null，真实 stopped/0/false 保留，JSON 与表格消费同一事实 | 完成 |
| S4 | TaskCoordinator 同时点重复节点期限判断；现行文档残留旧对象、广告配置关系和 v10 投影 | 期限归 TaskTree，保留附件检查；文档同步实际职责、有效配置及 v11 投影 | 完成 |

S1 不将其他跳的通信失败解释为未启动；只有插件正文未开放的可信握手边界保留 NotStarted。
RejectHandshake 未领取完成权时不分类、不通知，但适配器仍编码原合法失败，防止空响应变成非法握手。
握手拒绝与主动关闭保持不同尾部，报告确认、业务完成和真实退出不合并。

S2 的活动租约只保活计数状态，不反向拥有运行时；停止查询在活动锁外，获取不逐次分配。
准备失败与准备后放弃均保留既有执行账本及最后资源释放后的 Drained，不能提前归还实际线程或回调信用。
私有 PrepareRequest 返回失败候选，在其异常捕获边界外单次提交终态，避免终态提交自身抛异常时被当作准备
错误再提交；这是对原方案私有返回类型的局部细化，公开 PrepareTask 类型与外部行为不变。

S3 保留持久启用、临时运行意图、真实进程和启动预算的不同含义。已接纳 hook 取消后必须等待文件线程及恢复
实际结束才释放所持串行锁；导入等只持命令锁，进程维护另持监督锁。关闭期间不启动新代。
角色/启用操作按原规则回滚，组件成功提交后的启动失败保留文件提交事实。
用户明确选择修正 JSON 未知语义：字段及层级保留，缺运行快照用 unknown/null；可信遗留 PID 只补进程诊断。

### 复杂度取舍

本轮同时包含职责收拢和故障修复，不把生产代码行数增加表述为全面简化。收益在于调用者不再维护
Enter/Leave 与布尔量配对、不再伪造同步完成回调、不再改写恢复快照；代价是资源租约和取消等待边界
需要显式实现。交叉审查后删除握手拒绝的局部收尾类，改为统一异常边界后的顺序收尾；删除部署流程的
单调用者启动包装、未使用展示参数和无必要的共享错误状态写入。同步结果直接构造最终 TaskOutcome，
不保留只用于再次转换的中间 ExecutionOutcome。活动租约只共享计数状态，仍按既定方案表达所有权。

### 验证与剩余事项

本轮独立证据根为 `build/verification/architecture-20261021`；record.py 保存实际 argv、起止时间、
退出码、HEAD、工作区状态及执行前源码摘要。网络验证使用独立 user/network namespace、UID 1000、
全零 capabilities 和短 TMPDIR，不停止原有占用 8710/8720/8730 的服务。

验收覆盖：正式 Publication Source/Relay 原始错误矩阵和取消/换代；活动租约移动及真实尾部；同步准备拒绝、
重复和放弃；维护停止/启动/回滚失败、提交中取消和关闭；离线/在线/真实 stopped 的 JSON 与表格同义。
每阶段先验证相关消费者，最终执行计划指定的 Debug/Release 构建、六个相关 suite、LLVM 18 格式与 tidy、
两配置依赖检查及流/Compute/Workflow/PluginRuntime 的 ASan/UBSan。测试数量从实际选择记录，不预设通过数。

实施和最终统一验收产生以下实际结果，完整日志及源码摘要保留，不复用历史记录：

| 验证 | 当前结果与证据 |
|---|---|
| Debug/Release 正式构建 | 并行迁移稳定后均退出 0，32.269/31.016 秒；debug/release-production-stable |
| TaskTree/TaskCoordinator、插件六个消费者 | 2/2、6/6；debug-task-rules、debug-framework |
| 四组部署精确脚本 | 45+28+18+19，共 110 项通过；s3-simplified-* |
| ASan/UBSan 16 个流、执行实例及插件消费者 | 最终 16/16，CTest 15.87 秒；asan-build-complete、asan-tests-complete、asan-results.xml；仅沿用既有 BrpcLeak.supp，第三方 Conan 库未重新插桩 |
| 两配置目标依赖 | 稳定源码均退出 0；dependencies-debug/release-stable |
| 格式、Python/Proto | 最终 17 个手写 C++ LLVM 18 格式退出 0；AST、diff 空白及 Proto 字节检查通过；format-close、source-closure.json |
| LLVM18 tidy 的 14 个编译单元 | 首轮 21 个阻断均在测试的 optional/移后对象检查，修正后四个测试退出 0，最后执行实例再退出 0；tidy、tidy-tests-final、tidy-instance-final。生产 41 条、测试 114 条唯一提示已评估，无新增抑制 |
| Debug/Release 六集合最终 | 实际各选 105 项，Debug 105/105，CTest 250.32 秒；Release 105/105，194.63 秒，最后仅执行实例测试修正并精确重编 1/1、10.78 秒；debug-six-suites-complete、release-six-suites-stable、release-handshake-final |
| 最终源码闭合 | 最终完整选择、精确复验、Sanitizer、格式的摘要一致；较早记录仅执行实例测试文件变化，由最终三配置消费者覆盖；source-closure.json |

S1 首次消费者构建发现测试夹具把 protobuf Controller 当成 brpc Controller 调用双参 SetFailed，修正后编译通过。
随后一个取消测试错误要求已关闭流仍能交付迟到拒绝；已按既有关闭合同同时断言服务端合法失败编码及客户端
保守执行事实，未延长已取消流或改变生产政策。自然拒绝仍必须收到同一规范化失败。

六集合首轮期间，另一个任务在同工作区实施静态 Schema 10→11：测试先改六列插入、Schema 与解析器随后改动，
产生五列/六值、external_name 位置及版本断言不一致；本轮不修改或回退该任务文件。用户选择等待迁移完成再统一复验。
这项持久结构变化不属于本轮整改；迁移稳定前的构建和 Sanitizer 不能代表迁移后源码，已使用上表最终结果收口。
记录器随后把 resources/db、顶层 CMake/Conan/VERSION 加入摘要，避免遗漏静态资产来源。

首轮两模式各选 104 项，仅 102/104、98/104；迁移后新增脚本目标，选择变为 105 项。稳定后的 Debug 曾为
104/105，原因是新增测试把取消后的正常立即退役当成错误；修正后重新完整执行获得 105/105。
Release 完整选择后只有该测试变化，最终单消费者复验覆盖，不宣称一次完整运行覆盖后续所有测试源码调整。

本轮各阶段已完成，无遗留本轮生产接口或失败项。未覆盖 TSan、aarch64 实机、多机实网、性能/RSS 压测。
未提交、推送、部署或发布；CMake 双清单、类型别名与科学算法均不在本轮范围。

## 11. 2026-10-21：继续收敛状态归属与浅封装

### 目标、取舍和边界

用户要求重新判断第 10 节改动是否保留，并继续实现“模块更清楚、数据更集中、浅封装更少”。
保留已验证的错误分类、取消保活、同步准备、未知值和活动信用所有权，不整体回退。
本阶段只选择能够实际删除重复字段、调用方协议或独立转发层的改动，不把测试通过、类数量或文件长度作为收益。
在 HEAD `23e6d167` 的已有未提交改动上继续，保留并行静态身份库、Model 和打包修改，不提交、发布或部署。

| 项目 | 原代码证据 | 最终归属与实际删减 | 验收 |
|---|---|---|---|
| 控制 RPC 去除单消费者辅助层 | TaskInvocationRpcSupport 只有 TaskControlRpc 一个生产消费者，却再存控制 UUID 并经 std::function 调回同一 TaskCoordinator | 协议解码、目的实例校验、期限和回复留在 TaskControlRpc；删除辅助类、两个文件、重复身份、回调桥与独立目标，测试迁到真实协调器消费者 | 非法输入/目的实例、绑定授权、缩短期限、失败和 done 一次；所有正式 RPC/三角色消费者 |
| 准备记录只保存原始依据 | Request::budget 提前复制 assignment.binding、deadline、两种租约和停止闭包，唯一读取者 DispatchInput 随后又修改期限 | 删除持久 budget 成员；完整输入后、授权前局部组装交付值，准备期只有 Request 的原始记录 | 准备后取消/放弃、授权缩短、唯一准入、失败终态及资源实际释放 |
| 报告节点身份只存账本 | ExecutionExitLease 的 NodeInstanceId 唯一消费者是 Admit 把其复制回 Record；所有报告读取 Record | 节点身份直接移入 Record，删除租约字符串、getter 和私有构造参数；租约仍以 taskId 关联退出 | 重复/满额/失败准入、Returned/Drained、准确节点报告与后台重试 |
| 启用操作只回滚目标事实 | process_control 捕获整份 old_state，并要求调用者配对保存/恢复闭包；单实例失败可覆盖无关安装字段 | 单个写入端口在短文件锁内原子提交并返回原 bool；监督器保存本次旧值，只恢复目标 enabled，删除整库快照和第二闭包 | 原 False、首次写失败、启动/回滚失败、无关实例/端口/服务字段保持；取消、预算及临时意图 |

不合并真实不同的生命周期。Compute/Workflow 的活动、输入准入、请求尾部及退出账本分别保留。
显式 enable 与维护恢复的退避政策不同，不能为删除分支机械统一。TaskPublication 的通信行为和
ControlRuntime 的装配职责保持，不把独立协议或业务规则再次堆回 application。
HTTP v4、RPC v12、Proto、Model ABI 不变；静态 Schema 12 的并行迁移不属于本阶段。

### 阶段、依赖与验证

三组文件边界分别实施，最后统一核对：控制 RPC 与所属 CMake/依赖检查；PluginRuntime/ExecutionTracker；
Watchdog/process_control 及直接测试。协议辅助层删除必须同步正式调用者、独立目标和测试，不能留下兼容空壳。
预算组装若分配失败仍须发生在授权前；节点身份移交保持失败租约撤销与报告重试顺序。
启用写入只有原子提交成功才返回旧值，首次失败不做错误回滚，False 不与“尚未提交”混同。

验证优先覆盖新正式 TaskControlRpc、插件六个消费者和部署两组脚本，再扩到两模式正式构建、平台/传输/插件
消费者、两模式目标依赖和相关 Sanitizer。只对本阶段实际涉及的手写 C++ 做 LLVM 18 格式与 tidy；
已有通过结果不替代本阶段消费者证据。等待并行迁移稳定后统一复验，避免混合源码结果。
证据放在 `build/verification/architecture-20261021/structure/`；启用端口精确脚本保存在同父目录 `enable-port/`。

### 最终实施与验证结果

四项实现均已完成。控制 RPC 本次归并自身约净删 80 行生产代码，删除一个生产类、两个生产文件、
一个库目标、两条无用链接依赖和授权回调桥；新正式组件测试替换原可注入辅助对象的测试，
测试代码增加用于真实建树、冻结绑定和排空，不把测试增加误计为生产层级增加。
Request 删除持久执行预算，退出租约删除节点身份字符串、getter 和构造参数；
启用接口从两个成对闭包改为单个写入端口，恢复只修改目标布尔值，没有新增策略类、框架或依赖。

保留第 10 节的修复，原因分别是避免瞬时拒绝误摘除、领取完成权后才运行政策、真实尾部占用信用、
准备结果直接返回、文件线程取消保活和未知值准确。它们是局部正确性与所有权收益，
不能据此宣称整个项目已经结构简化；本节以实际删除的状态副本、调用层和调用方协议补齐结构收益。

并行静态 Schema 12 / Model 任务已完成后，才执行下列统一复验。该任务的格式、打包和身份解析改动完整保留，
测试使用共同源码；本节不把静态格式变更归入结构优化，也不操作现有部署数据库。

| 实际命令 / 范围 | 结果与证据 |
|---|---|
| `DCP_BUILD_JOBS=2 DCP_OFFLINE=1 bash scripts/build.sh debug`、`release` | 两模式退出 0，27.077/35.593 秒；debug/release-production |
| 官方 `run_tests.py <mode> --regex` 选择新 TaskControlRpc、插件六消费者、Watchdog 和 deployment_control | 两模式均实际 9/9；debug/release-targeted。退出报告重试测试属于 PluginRuntimeTest |
| `DCP_BUILD_JOBS=2 python3 scripts/run_tests.py debug --suite transport --suite platform --suite plugin_framework --suite scripts --suite model --suite fast_acoustic -- --parallel 3` | 105/105，CTest 293.40 秒，含消费者构建 339.603 秒；debug-six-suites |
| 同上 Release | 105/105，CTest 230.24 秒，含构建 272.845 秒；release-six-suites |
| 最终 `--regex '^dcp_platform_task_control_rpc_test$'` | 两模式精确重编各 1/1；debug/release-rpc-final。只补充最后的测试常量命名修正 |
| 现有 ASan/UBSan 配置重生成并按准确 DCP_BUILD_TARGETS 构建，隔离网络中运行 | 17/17，CTest 14.79 秒；asan-configure、asan-build、asan-build-final、asan-tests、asan-selection.json、asan-results.xml |
| `python3 scripts/verify.py format` 六个手写文件；`tidy --mode debug` 四个 cpp | LLVM18 均退出 0；format、tidy；最终测试单文件 format-test-final、tidy-test-final。最终 16 条提示已分类，无阻断、新抑制或门禁放宽 |
| `python3 scripts/ci/check-target-dependencies.py --build-dir build/debug`、`build/release` | 两模式实际头、生产禁链、独立消费者及动态库检查通过，32.919/46.201 秒；dependencies-debug/release |
| 两模式 `ninja -C build/<mode> -t targets all` | 旧辅助库目标实际消失，新正式测试目标存在；target-removal.json |
| 精确启用脚本、AST、旧引用零及空白检查 | Watchdog 45/45、部署 31/31（新增 3 项），证据在 enable-port；static 与 git diff --check 通过 |
| 最终实现、测试、静态资产和文档摘要核对 | source-closure.json；通过记录与当前代码闭合，Proto/Conan/VERSION 未变 |

新部署回归分别证明：首次原子提交失败不回滚写入且原运行意图恢复；旧值 False 合法恢复；
提交后新增的其他实例、端口和服务管理字段不被单实例回滚覆盖。正式控制 RPC 五个测试覆盖目的代次、
非法请求、真实绑定错误、短期限、关闭拒绝和 done 一次；准备放弃、重复准入、授权缩短、取消及报告尾部由原消费者验证。

静态分析首轮 17 条提示中的新测试常量名已修正；最终 16 条包括既有头初始化 8、既有头命名 3、
拥有型值参数 3、既有子流 optional 转换 1、GTest 展开复杂度 1。后者不通过拆分生产职责消除。
完整六集合的消费者构建后仅该测试命名文本变化，两个模式的精确重编复验及 Sanitizer 覆盖最终文本；
不声称完整运行本身发生在此文本调整之后。

验证保留现有服务，使用独立 user/network namespace、UID 1000、零 capabilities 和短 TMPDIR。
Sanitizer 仅沿用既有 BrpcLeak.supp，第三方 Conan 库未重新插桩。未覆盖 TSan、aarch64 实机、
多机实网或性能/RSS 压测；不承诺未经测量的吞吐或内存百分比。没有遗留本轮接口迁移或失败项。
现行架构、参考及所属 README 已同步。未提交、推送、部署或发布。

提交前补充复核：新增历史快照 resources/db/migrations/schema_010.sql 的 CRLF 已统一为仓库规定的 LF，
SQL 逐行内容保持一致。官方命令 python3 scripts/run_tests.py debug --regex '^dcp_scripts_plugin_db_migration_test$'
-- --parallel 1 实际选择并通过 1/1（CTest 2.77 秒），证据为 structure/migration-lf-final。
此前完整选择和 Sanitizer 对应换行调整前的静态资产，最终迁移消费者补充覆盖；其余实现和测试未变。
提交前源码与暂存摘要核对见 structure/commit-source-closure.json。同步修正上下文的静态身份描述及
现行架构中 task_control 归属 task 的旧文字，不涉及生产行为变化。
