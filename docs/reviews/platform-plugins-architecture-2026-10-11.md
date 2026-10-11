# Platform 与 Plugins 架构和实现审查

审查日期：2026-10-11。源码基线：`f69bb0ae3b56e698ad385b5bdb1f069b26e3a36c`。

## 结论与范围

当前按业务域组织源码、按 values/state/transport/assembly 隔离构建职责的方向可以继续保持。
本轮的主要问题在执行事实、资源归还、登记提交和停止尝试的维护方式。建议先修复三个已复现的正确性问题，
再收拢各跳执行绑定的状态迁移、工作流集合状态和整代停止预算。

近期优化已经有效解决了部分大职责混合：`f69bb0ae` 将 Platform 的角色能力及整代资源归属封装到
ControlRuntime、ExecutionRuntime、PlatformGeneration；`0619169b`、`74656efc` 收拢了公共合同和数据规则，
当前正式协议为 HTTP v3 / RPC v7。旧审查中的 Components 大清单、平台与插件互相链接、重复根执行入口等问题，
不能再作为当前问题重复列出。

本轮审查范围为 `src/platform/`、`src/plugins/` 的模块职责、构建依赖、公开接口和关键完整行为，
并追读对应测试及 contracts/data/transport 的直接消费者边界。未修改生产实现；交付为审查和后续重构方案。
开始时 WSL Git 没有已跟踪文件改动，三个离线依赖归档及 `data/` 为原有未跟踪内容，均保留。
Windows Git 对 WSL 文件模式的误报不作为工作区变更依据。

验收判断依据是现行架构、模块 README、DcpModules 职责清单和代码可理解性标准。
行数和函数长度只用于定位阅读入口，不作为拆分类或认定缺陷的依据。

### 模块覆盖与保留设计

| 范围 | 当前设计判断 | 本轮重点 |
|---|---|---|
| platform/application | 角色能力与整代所有权已收拢，继续沿用 | 停止预算、等待和失败保留的完整性 |
| platform/job | Job 状态、结果发布、任务树职责有区别，继续分开 | Binding 的退出、尾部与信用迁移，绑定事务 |
| platform/node | 纯值目录、同步服务、登记会话和通信的分层合理 | 登记/报告提交边界及消费者兼容性 |
| platform/execution | 本机任务与插件目录各有权威范围，继续保留 | 拒绝登记的副作用、真实退出收敛、状态轮询 |
| platform/api | HTTP 适配和下载租约边界合理 | 已验证输入与最终结果的消费者行为，未提出重新拆网关 |
| platform/projection | 单向、非权威、后台完整快照对账合理 | 停止尾部和写入成本，未提出让数据库参与调度 |
| plugins/framework | 作者接口、运行机制、登记和装配目标已隔离 | 停止尝试、退出记录、共享资源、集合状态与结果规则 |
| plugins/model | 包、动态库、执行器职责清晰，RAII 所有权应保留 | 操作合同字面量和进程公共启动政策的维护入口 |
| plugins/acoustic | CalculationSession 集中每次计算的状态，准备/codec/汇总分工合理 | 工作流框架消费者及公共启动政策；不拆散科学流程 |

Compute 与 Workflow 的运行机制确有区别；控制端 Binding、本机 LocalTask、插件 ExecutionTracker 证明不同跳的事实。
本轮不建议合成一个通用运行时或全局执行账本，也不建议改变当前六个 Platform 业务目录。

## 审查发现

本节保留审查基线的发现及定位；当前整改状态和实际验证见文末实施记录。

P1 表示应优先处理的可靠性缺陷；P2 表示条件性正确性问题或明显的状态/职责维护成本；P3 表示后续维护改善。
“已复现”指隔离消费者实际失败；“静态确认”指代码直接显示的差异；“结构问题”不等于已经发生运行故障。

| 编号 | 优先级 | 性质 | 问题与维护方向 |
|---|---|---|---|
| R01 | P1 | 已复现 | 未确认退出记录被淘汰；区分本机 Drained 与上游已接管事实 |
| R02 | P2 | 已复现 | 拒绝旧实例登记会删除新实例；先完整校验，再原子提交目录变更 |
| R03 | P2 | 已复现 | 宿主停止重试复用旧完成记录；按本次尝试等待和返回结果 |
| R04 | P2 | 静态确认 | Platform 停止预算分散且有无期限 Join；整代维护绝对期限与收尾阶段 |
| R05 | P2 | 结构问题 | 执行绑定的多字段不变量由多处修改；在各跳所属记录中封装迁移与资源领取 |
| R06 | P2 | 结构问题 | 工作流集合状态由平行数组与外部索引操作组成；用集合对象维护槽位和预算 |
| R07 | P2 | 静态确认 | 运行机制与统一入口的共享资源一致性依赖调用者；收窄正式构造入口 |
| R08 | P2 | 静态确认 | 作者接口和账本的进度合法性不同；复用已有进度值规则 |
| R09 | P2 | 静态确认 | 候选结果与诊断保留规则分散且不对称；统一规则，保留必要边界复核 |
| R10 | P2 | 静态确认 | 单线程串行执行状态 RPC；建立有界、可停止的事实收敛通道 |
| R11 | P3 | 静态确认 | 两个 Main 重复公共进程政策，Model 合同重复字面量；各归所属维护入口 |
| R12 | P3 | 静态确认 | 部分现行说明仍为 v6/schema 6；随实际合同同步文档 |

### R01：未确认的插件退出事实可能被容量回收丢弃

证据：[ExecutionTracker.cpp:65](../../src/plugins/framework/execution/ExecutionTracker.cpp#L65)、
[ExecutionTracker.cpp:137](../../src/plugins/framework/execution/ExecutionTracker.cpp#L137)、
[PluginHostApp.cpp:215](../../src/plugins/framework/application/PluginHostApp.cpp#L215)。

Admit 在容量满时直接找一条 Drained 记录删除；SetPhase 先记录 Drained，再调用没有确认结果的 reporter。
正式装配还丢弃了 TaskInvocationClient::Report 的 bool 返回值。因此“本机资源已退出”和“上游已收到退出证明”
没有分别建模。报告失败的事实虽然暂时可查询，却可能在下一次满载准入时消失。

隔离探针将容量设为 1，令退出报告抛异常，然后接纳第二个任务：第一条记录查询为空，第二个任务被接纳。
这是当前生产库的实际行为。结合
[NodeExecutionService.cpp:459](../../src/platform/execution/NodeExecutionService.cpp#L459)，
若上游在记录被淘汰前尚未获得退出事实，后续 unknown 查询无法证明退出，任务记录和控制信用可能持续保留。
本轮复现了账本事实丢失，没有模拟 65536 条生产负载下的完整两跳停机故障。

优化：ExecutionTracker 自己管理退出报告的待确认状态；报告端口返回确认结果，确认失败保留退出快照并允许重试。
只回收已被上游接管的事实，未确认记录占满容量时拒绝新准入。节点接管 Drained 后继续独立负责向控制端报告，
不能等待控制端整树回收才确认插件报告，也不能以发送动作代替接管确认。
现有 v7 Report 响应已经有 accepted，可先修改内部 C++ 端口，不增加 Proto 字段。

验收：报告失败后容量满载、查询恢复、重复报告、取消后迟到 Drained、同 endpoint 新实例，以及
“插件→节点已确认但节点→控制未确认”。信用和记录最终回收一次；任何 unknown 都不能推导真实退出。

### R02：旧实例登记被拒绝前已经移除了同端点的新实例

证据：[PluginCatalog.cpp:82](../../src/platform/execution/PluginCatalog.cpp#L82)。

ReplaceVerified 先移除同 endpoint 的当前实例，然后才检查 retired 表中同 UUID 的冻结登记是否一致。
当旧 UUID 仍持有在途预留、新 UUID 已占用原 endpoint，旧 UUID 再带冲突的 instanceName 或能力重登记时，
方法返回 kConflict，但新实例已经被删除。这是失败返回带有目录提交副作用。

隔离探针实际得到：kConflict、新实例 Contains=false、在线 Count 从 1 变为 0。
Probe 和登记 ticket 会缩小外部请求触发窗口；本轮确认的是目录核心合同缺陷，未声称已复现正式登记 RPC 的完整触发链。

优化：先校验当前登记、retired 冻结登记和发布冲突，完整准备新记录、路由索引和移除事件，再一次提交。
失败维持原在线实例、retired 信用及索引。提交后的通知仍在锁外执行。
同一修改同时核对容器分配失败：目前先删除旧实例、再 emplace/insert 的顺序也缺少提交回滚保护。

验收：旧 UUID 在途、新 UUID 替换、冲突旧 UUID 重登的三步组合；拒绝后新路由和信用均保留。
合法同 UUID 重登继续沿用真实在途数量；迟到旧释放不触碰新 UUID；索引安装失败不留下半提交目录。

### R03：PluginHostApp 的并发 Stop 可能读取上一次尝试的结果

证据：[PluginHostApp.cpp:445](../../src/plugins/framework/application/PluginHostApp.cpp#L445)、
[PluginHostApp.cpp:486](../../src/plugins/framework/application/PluginHostApp.cpp#L486)。

stopTransition 在 Start 时只建立一次。首次 Stop 失败后 completed 已为 true；重试仍把这个对象用作 transition，
并发 Stop 的等待谓词立即满足，返回旧 succeeded。资源清理尚未完成时，调用者收到的是前一次结果。

探针先制造真实执行超出停止期限，再让算法退出；重试进入执行器析构后用屏障暂停。
此时并发 Stop 提前返回 false，释放屏障后实际重试返回 true。现有“初次并发停止”与“失败后顺序重试”回归均通过，
它们没有覆盖这两个条件的组合。

优化：一次 Stop 尝试有独立的完成记录和结果，等待者固定等待所见尝试。
不能仅把复用 Transition 的 completed 清零，因为旧等待者仍可能持有同一个对象。
首次停止的绝对期限继续保留；“资源代次”“停止尝试”“准入关闭”“通信收尾”分别表达。
后续可把现有 Generation 的装配、关闭和通信线程归入 PluginHostGeneration，让 App 只协调生命周期，
与 PlatformGeneration 的职责划分保持一致；不建立跨进程的通用 App 基类。

验收：首次失败后的并发重试、慢执行器析构、登记尾部阻塞、并发 Start，以及启动回滚未排空。
并发等待者必须得到对应尝试的结果；失败保留同代资源，成功后只生成一次新实例身份。

### R04：Platform 的停止期限没有整代维护入口

证据：[PlatformGeneration.cpp:138](../../src/platform/application/PlatformGeneration.cpp#L138)、
[ControlRuntime.cpp:181](../../src/platform/application/ControlRuntime.cpp#L181)、
[ExecutionRuntime.cpp:226](../../src/platform/application/ExecutionRuntime.cpp#L226)、
[NodeExecutionService.cpp:288](../../src/platform/execution/NodeExecutionService.cpp#L288)。

NodeExecutionService 每次 Stop 使用新的 wait_for(shutdownTimeout)；子代理又领取完整 timeout；
控制任务和数据客户端则分别固定等 5 秒。Job 写入、RPC/HTTP Join、节点会话停止和投影停止还有同步等待。
因此 shutdownTimeout 目前是部分局部等待预算，不能解释为整次 Platform Stop 的时间上限。
HTTP 选项已经说明低速下载可能延长 Join，本轮没有把这个已知限制描述成新发现的必现挂死。

优化：PlatformGeneration 在首次停止时建立绝对期限，所有可限时阶段接收同一 deadline。
阻塞 Join 和后台通知源由整代拥有收尾操作；超期返回失败时保留该操作及其被借用对象，后续 Stop 观察同一收尾进度。
不得以 detached 线程引用即将销毁的 Generation，也不得为了满足期限提前关闭真实退出报告通道。
同时明确 Stop 超期后的运维行为；若维持某些等待无界，配置和接口必须直接说明范围。

验收：control/combined/execution 三角色、较小自定义 timeout、慢结果写入、低速下载、阻塞报告/登记/投影，
以及 RPC 已停但客户端尾部未退。每个失败阶段能继续排空，重复 Stop 不暗中刷新首次预算。

### R05：各跳执行绑定的合法迁移仍由多处代码共同拼装

证据：[TaskCoordinator.cpp:62](../../src/platform/job/TaskCoordinator.cpp#L62)、
[TaskCoordinator.cpp:115](../../src/platform/job/TaskCoordinator.cpp#L115)、
[TaskCoordinator.cpp:236](../../src/platform/job/TaskCoordinator.cpp#L236)、
[NodeExecutionService.cpp:317](../../src/platform/execution/NodeExecutionService.cpp#L317)。

控制 Binding 的 executionExited、transportDrained、computeCredit、stopReason、reservation 分别被
Call::Complete、Call 析构、报告、取消和 ReleaseCompute 修改。本机 LocalTask 已有 Observe/IsDrained，
但执行权、逻辑关闭和未启动证明仍在外围直接赋值。读者需要追读多个入口才能确认何时可以归还资源。
控制端还在账本锁内 reset NodeReservation，析构会再取得节点目录锁；本机已经采用锁内领取、锁外析构的方式。

BindCall 只回滚目的地安装的一部分，而子树准入、taskRoots、taskRecords 和完成闭包接管位于调用方。
需要区分“尚未派发即可回滚”和“已经交给执行端口只能保留未知事实”，避免分配异常后留下没有退出来源的绑定。
本轮没有用任意执行端口抛异常冒充正式派发故障的端到端复现。

优化：优先在现有 Binding/LocalTask 内封装 RecordCompletion、RecordExecutionExit、RecordTransportDrain、
RequestCancel、ClaimExecution、TakeReleasedReservation 等业务迁移；Root 维护树封口和索引。
调用者取得需要释放或通知的对象后，在锁外执行。绑定接管以一个事务覆盖树、索引、计数和完成权，
明确派发前回滚与派发后保留的边界。保持控制、本机和插件三个账本的独立权威范围。

| 独立事实 | 含义 | 能否单独释放真实信用 |
|---|---|---|
| 逻辑结果已交付/根已封口 | 客户端或父调用不再等待 | 不能 |
| 执行已退出/明确未启动 | 当前准确 taskId 的执行结束 | 不能 |
| 传输和捕获已排空 | 本跳借用结束 | 不能 |
| 执行与传输均结束 | 当前绑定的真实使用期结束 | 可以，且只能一次 |
| 上游接管退出事实 | 本跳退出记录可以按政策回收 | 不替代前述资源条件 |

验收：内联完成、重复完成、取消先到、未启动证明迟到、实际退出先于传输、传输先于退出、绑定分配失败，
以及锁外释放导致的重入。通过消费者测试核对树、节点预留和 Compute 信用同时收敛。

### R06：工作流集合对象没有完整拥有自己的状态协议

证据：[WorkflowRuntime.cpp:53](../../src/plugins/framework/execution/WorkflowRuntime.cpp#L53)、
[WorkflowRuntime.cpp:299](../../src/plugins/framework/execution/WorkflowRuntime.cpp#L299)、
[WorkflowRuntime.cpp:486](../../src/plugins/framework/execution/WorkflowRuntime.cpp#L486)。

BatchCompletion 使用 results、retainedBytes、claimed 三个平行数组，Session::Call 又维护 consumed、cancellations、
submitted、observed，并直接读取和修改集合内部结果。领取结果额度、物化 DataRef、消费后重新计费、Abandon
之间的合法顺序隐含在调用方。这个维护成本来自同一集合状态跨对象暴露，并非 WorkflowRuntime 文件长。

优化：一个内部 CallBatch 对象集中槽位状态、结果保留、完成领取、待消费索引及取消责任。
用一组 Slot 表达同一索引的相关字段，对外提供领取、完成、取得可消费项、记录消费和封口行为。
Session 保留父 activity、等待/恢复、清理通道及上下文职责。初期保持作者 Call 接口和结果顺序，
codec/observer 在父 activity 内且锁外运行，输入与退出租约继续覆盖回调真实尾部。

验收：重复回调、物化失败、结果总预算边界、消费清空大载荷、恢复排队时取消、首错停止、零字节尾部、
惰性窗口及同实例 activity=1 的 Workflow→Compute 消费者。不能用新的字节计数代替通信尾部排空。

### R07：PluginRuntime 的共享运行资源不变量没有在正式构造入口建立

证据：[PluginRuntime.h:53](../../src/plugins/framework/execution/PluginRuntime.h#L53)、
[PluginRuntime.cpp:196](../../src/plugins/framework/execution/PluginRuntime.cpp#L196)、
[PluginHostApp.cpp:164](../../src/plugins/framework/application/PluginHostApp.cpp#L164)。

接口要求 Compute/Workflow 和 options 使用同一实例及共享账本，但允许分别交付已经构造的运行机制和
另一组 admission/activity/shutdown/executions。ValidateMechanisms 检查广告和部分 Compute 容量，
没有证明共享对象一致；无 Compute 时直接返回，也没有核对 Workflow 实际容量。
当前正式 Host 手工接线是正确的，问题是该合法性只能从装配调用方得知。

优化：收窄正式入口，由 PluginRuntime 一次建立实例共享状态，再从作者执行器和机制配置构造 Compute/Workflow。
Host 继续拥有数据、通信、登记和整代生命周期；Runtime 不引入 Platform 或 protobuf。
若保留机制注入入口，必须建立可验证的共享资源与实际容量约束，并明确它的低层消费者范围。
不要只添加一组名称更短的指针包装而继续允许两套不一致状态。

同时清理必填 taskId 的旧可选建模：
[PluginRuntime.cpp:271](../../src/plugins/framework/execution/PluginRuntime.cpp#L271)
将字符串赋给 optional 后，!taskId 不能判断空字符串。正式 v7 解码另有绑定校验，这里是失效的局部表达，
不是已经证实的线上授权绕过；应使用有效绑定及“尚未领取执行租约”两个不同事实。

验收：Compute-only、Workflow-only、混合实例、共享 activity=1、实例降低容量、配置不一致的拒绝，
及错误/空绑定不进入业务。独立作者接口消费者继续不链接运行库。

### R08：相同进度规则在作者接口和执行账本中不同

证据：[WorkflowContext.cpp:75](../../src/plugins/framework/execution/WorkflowContext.cpp#L75)、
[ExecutionContract.h:188](../../src/contracts/ExecutionContract.h#L188)、
[ExecutionTracker.cpp:172](../../src/plugins/framework/execution/ExecutionTracker.cpp#L172)。

WorkflowContext 允许空 stage 和长度 129–256；共享 IsValidExecutionProgress 要求非空且不超过 128。
独立作者上下文会接纳的进度，在正式执行账本中抛异常，可能被工作流边界映射为 execution_failed。
这是同义业务规则的实际差异，不是跨信任边界重复检查本身有问题。

优化：WorkflowContext 的 WorkflowProgress 转换后复用已有 IsValidExecutionProgress；revision 仍由账本赋予。
协议边界、作者接口和账本可以各自保留必要校验时机，但使用同一值规则。

验收：空 stage、128/129 字节、total=0、completed>total，以及独立上下文和正式 Runtime 的相同输入。

### R09：候选结果的约束有多个维护入口，失败诊断策略不对称

证据：[ComputeRuntime.cpp:45](../../src/plugins/framework/execution/ComputeRuntime.cpp#L45)、
[WorkflowRuntime.cpp:656](../../src/plugins/framework/execution/WorkflowRuntime.cpp#L656)、
[PluginRuntime.cpp:50](../../src/plugins/framework/execution/PluginRuntime.cpp#L50)。

Compute 的 BoundResult 检查成功字节、非法成功错误码，并对超过 min(maxResultBytes,64KiB) 的诊断清空。
Workflow 只在返回处核对成功结果大小；统一 Request 又校验候选 schema、成功预算和失败码。
因此同一候选失败的诊断保留在两种机制中不同，新增一项结果规则需要检查多个位置。
线上 codec 另有 64KiB 截断，这只能证明线上封装有界，不能代替 Runtime 内部的拥有内存政策。

优化：候选结果的共同合法性和诊断保留政策在插件运行模块有一个规则入口，Compute/Workflow 共用。
PluginRuntime 继续唯一负责实际回执、输出发布和最终提交。机制在交付前的资源保护、RPC 对不可信结果的
字节/回执复核仍保留；分别说明运行期保留额度与线上编码额度，不能简单删掉所有重复 if。

验收：同样候选输入经过两种机制的结果政策一致；成功上限、巨大失败诊断、非法失败码、schema 失配、
输出发布失败、取消与最终提交竞争，及编码失败不改写账本终态。

### R10：执行事实收敛通道把大量短 RPC 串行为长尾

证据：[NodeExecutionService.cpp:459](../../src/platform/execution/NodeExecutionService.cpp#L459)、
[NodeExecutionService.cpp:487](../../src/platform/execution/NodeExecutionService.cpp#L487)、
[ExecutionRuntime.cpp:154](../../src/platform/application/ExecutionRuntime.cpp#L154)、
[ExecutionControlClient.h:22](../../src/platform/execution/ExecutionControlClient.h#L22)。

Monitor 一轮取最多 64 个 LocalTask，然后在一个线程中依次执行取消、查询和报告。
查询/取消客户端默认 200ms，任务报告也采用 200ms 控制期限；这意味着“每次短 RPC”不保证整轮收敛及时。
仅 64 个查询均耗尽期限，按配置预算就有约 12.8 秒的串行等待，尚未计入取消和报告。
这是静态预算分析，未测得生产 P99 或吞吐退化。
每次查询/取消还重新建立客户端对象；不能由此断言 brpc 每次都新建 TCP 连接。

优化：执行域拥有一个有界事实收敛通道，对当前实例共享通信客户端，按需要及重试退避调度查询/取消/报告。
主动报告已确定的状态优先收敛，未知查询保持未知。限制并发、总待处理量和一次停止尝试的剩余时间，
不为每个任务建立常驻线程，也不把轮询实现或时钟移进 contracts 值目标。

验收：多个慢或失联插件混合快速插件，取消与 Drained 报告的公平性、重复提交合并、旧 UUID 回调隔离、
队列满载和停止排空。性能改善须在固定负载下测量后再声明。

### R11：公共进程政策和 Model 操作合同有重复维护入口

证据：[ModelMain.cpp:119](../../src/plugins/model/ModelMain.cpp#L119)、
[ModelMain.cpp:145](../../src/plugins/model/ModelMain.cpp#L145)、
[AcousticMain.cpp:128](../../src/plugins/acoustic/AcousticMain.cpp#L128)。

两个 Main 分别实现 config 与 CLI 混用拒绝、公共配置转入 options、RPC body 上限、日志/信号、退出保障和
Start/Run/Stop 顺序。公共参数或生命周期政策改变时，需要同步两个程序；inspect/verify 的具体加载行为则不同。
[ModelMain.cpp:107](../../src/plugins/model/ModelMain.cpp#L107) 与
[ModelExecutor.cpp:44](../../src/plugins/model/ModelExecutor.cpp#L44) 还分别维护 model.invoke / model.json / 1。

优化：公共启动政策归 framework/application 的函数或明确进程入口能力；具体 Main 保留包加载、静态身份、
声学数据配置以及不同 inspect/verify 输出。先收拢服务运行阶段，后按实际公共字段收拢 CLI 转换，
不为两个程序建立扫描插件的通用 Factory。Model 操作/schema 定义归 plugins/model，供描述和执行适配共同使用，
不上移为所有 Platform 消费者必须依赖的业务合同。

验收：现有 flags/YAML 优先级、混用拒绝、describe_config、inspect、verify 和服务模式；错误退出码、
SIGTERM、启动回滚及 Model 的 string_ref/cstr ABI 保持。声学加载器继续只在启用 calculate 时读取 datasets。

### R12：现行入口的协议与 Schema 说明存在漂移

证据：[AGENTS.md:27](../../AGENTS.md#L27)、[AGENTS.md:62](../../AGENTS.md#L62)、
[model/README.md:18](../../src/plugins/model/README.md#L18)、[NodeService.h:65](../../src/platform/node/NodeService.h#L65)。

AGENTS 仍描述 RPC v6、v6 目标及投影路径；Model README 仍写 v6/schema 6；NodeService 的登记注释仍写 v3 Worker。
当前源码、CMake 和架构入口为 v7/schema 7。未来维护者可能因此写出旧协议消费者或误解登记约束。

优化：同步当前规范、README 和接口注释；核对投影路径时区分 C++ 默认值、YAML 配置及受管安装路径。
保留明确历史记录中的版本，不通过全仓替换旧版本字符串完成整改。
本轮审查记录当前差异，没有更改用户提供的协作规范或重写历史验收记录。

## 重构方案与阶段验收

### 目标、非目标与兼容性

目标是让失败登记无副作用、退出证明可恢复、并发停止等待正确，并让各跳记录拥有状态不变量，
各整代对象拥有停止预算，共同规则在所属模块单点维护。

非目标：不改变三种 Platform 角色、六个业务目录、独立插件进程、科学公式、Model ABI、HTTP v3、
RPC v7 字段及静态数据库 Schema；不重建 SDK，不把运维投影参与调度，不新增运行时依赖或升级 C++ 标准。
不进行全仓命名/格式重排。投影的全量 SQLite 对账和声学峰值预算可另测量评估，未列为本轮强制重构项。

本方案主要涉及内部 C++ 接口。R01 可使用现有 Report accepted 形成确认；R08 收紧作者接口到现有核心合法性，
应注明兼容性影响。WorkflowContext 的公开 Call 语义先保持；构造入口、停止接口及 reporter 修改必须同步正式装配、
通信消费者、测试和对应 README。公共值合同继续不引入锁、线程、brpc 或 protobuf。

### 阶段、依赖与交付

| 阶段 | 修改范围与完整行为 | 依赖与风险 | 验收与交付 |
|---|---|---|---|
| S0 基线 | 固定当前 HEAD、用户差异、职责/消费者及测试选择 | 已完成本轮审查基线；实施前重新核对工作区 | 保留本报告与三项复现，确定红色回归进入哪个正式目标 |
| S1 正确性闭环 | R01 退出事实确认/保留；R02 拒绝登记无副作用；R03 停止尝试独立完成 | 先做三个小范围行为修复；防止确认产生依赖环或停止新分配故障 | 三项复现转成正式回归并通过；补两跳报告失败、目录信用、失败后并发 Stop |
| S2 整代停止 | R04；PluginHostGeneration 归属和停止阶段 | 依赖 S1 尝试语义；阻塞收尾线程必须由整代拥有 | 三角色及宿主的期限、尾部、失败保留、重试、重启消费者；同步生命周期文档 |
| S3 执行绑定 | R05；根/子接管事务、记录迁移、锁外归还 | 依赖退出确认及停止语义稳定；不能合并三跳账本或提前释放信用 | 根/子、内联/迟到/重复、分配失败、取消/停止竞争；树和实际预留同时归零 |
| S4 插件状态与规则 | R06–R09；CallBatch、正式构造入口、进度及候选结果政策 | 依赖 S3 资源归还边界；不能破坏单槽工作流让出/恢复 | Compute-only/Workflow-only/混合、活动额度1、结果预算与首错、作者接口及声学消费者 |
| S5 收敛与维护入口 | R10–R12；有界事实收敛、公共进程政策、Model 合同和现行说明 | 先保持结果语义，再测公平性/负载；独立插件 CLI 不强行合并 | 多慢节点负载与停止；正式 Model/Acoustic 进程、配置和退出合同；实际依赖门禁 |
| S6 最终验收 | 对完整修改链统一验证并收口剩余事项 | 冻结最终源码后执行；旧日志不代替本轮结果 | Debug/Release 完整回归、实际依赖、相关格式/tidy、必要 Sanitizer 和真实三拓扑 |

每阶段交付实现、调用者、必要回归和当前说明，不能先改接口、把消费者留到下一阶段。
S1 可按三个行为分别形成可验证修改；若只推进最低必要范围，先完成 S1，再同步 R08 的值规则差异。
S2–S5 的结构优化可以在正确性闭环之后逐阶段实施，无须一次改完所有文件。

### 验证矩阵

1. **值规则与失败提交**：PluginCatalog、TaskTree、ExecutionTracker、进度和候选结果的容量、拒绝、索引一致性。
2. **实际生命周期**：Host/Platform 的并发 Start/Close/Stop、启动回滚、重试、回调捕获和执行器析构、最终报告。
3. **正式消费者**：Job→Node→Plugin、Workflow→Compute；combined 本地派发和分离角色；Model 真实动态库及声学工作流。
4. **资源证据**：根/子记录、Compute 信用、节点/插件预留、输入/数据/通信尾部最终归零；unknown 期间不提前释放。
5. **工程边界**：改动文件 LLVM 18 格式/tidy，真实目标及头闭包，作者接口隔离；生命周期变更选择 ASan/UBSan，
   涉及并发状态时增加对应 TSan 专项，不能仅以单元目标退出 0 验收。

构建/测试沿用 `./scripts/build.sh`、`./scripts/run_tests.sh`。最终完整 Debug/Release、三拓扑与相关 Sanitizer
属于实施阶段的验收，本轮审查没有用历史完成记录替代它们。

## 审查阶段实际验证与证据边界

以下保留审查阶段的基线与红色证据；授权整改后的实现和最终验证见末尾“整改实施记录”。

命令均在 WSL 仓库根目录执行。Windows Git 的 UNC 所有权/文件模式差异和第一次正则 shell 解析错误，
没有作为测试通过或源码问题证据；改用 WSL Git 和 WSL `--exec` 直接参数传递后取得下列结果。

| 命令 | 实际结果 | 证明范围 |
|---|---|---|
| `git status --short`、`git rev-parse HEAD` | HEAD 如上；开始时无已跟踪修改 | 保留原有缓存及 data，未提交或修改生产源码 |
| `python3 scripts/ci/check-target-dependencies.py --build-dir build/debug` | 退出 0 | 生产禁链、核心源码、真实头闭包、独立测试链接和动态库检查 |
| 下列定向 `run_tests.sh` | 17/17，通过；增量构建无待构建项 | 当前关键生命周期、工作流与消费者基线 |
| `./scripts/run_tests.sh debug --regex '^dcp_platform_execution_plugin_release_catalog_test$'` | 1/1，通过 | 当前插件目录已有用例基线 |
| `python3 build/reviews/platform-plugins-2026-10-11/run_probes.py` | 三个探针各退出 1，按预期暴露缺陷 | R01/R02/R03 的红色行为证据；不表示整改已完成 |

```bash
./scripts/run_tests.sh debug --regex '^(dcp_platform_(job_task_coordinator|job_task_tree|execution_service|application|application_combined_lifecycle|node_session|api_service|projection_runtime_db)_test|dcp_plugin_(runtime|compute_runtime|workflow_runtime|host_lifecycle|process_options|registration_session)_test|dcp_model_(executor|package)_test|dcp_acoustic_workflow_test)$' -- --parallel 4
```

隔离探针复用当前 Debug 的正式库、消费者编译参数和链接闭包，仅在忽略的 build 目录生成新的消费者。
没有修改生产源码，也没有把红色用例注册进默认测试集合：

- [退出账本探针](../../build/reviews/platform-plugins-2026-10-11/ExecutionTrackerProbe.cpp) 与 [日志](../../build/reviews/platform-plugins-2026-10-11/ExecutionTrackerProbe.log)。
- [停止重试探针](../../build/reviews/platform-plugins-2026-10-11/PluginHostStopProbe.cpp) 与 [日志](../../build/reviews/platform-plugins-2026-10-11/PluginHostStopProbe.log)。
- [目录拒绝探针](../../build/reviews/platform-plugins-2026-10-11/PluginCatalogProbe.cpp) 与 [日志](../../build/reviews/platform-plugins-2026-10-11/PluginCatalogProbe.log)。
- [编译/运行脚本](../../build/reviews/platform-plugins-2026-10-11/run_probes.py)。这些红色工件保留历史证据，对应行为已在实施阶段迁入正式回归。

审查阶段尚未执行 Release 全量、Debug 全量、Sanitizer、Docker/安装包、aarch64 实机、生产规模故障负载或科学参考重放。
审查阶段的结论是三项缺陷已复现、其余差异或结构问题有静态证据；当时十二项建议仍待实施和相应行为验收。

## 整改实施记录

用户于 2026-10-11 授权执行上述方案。沿用本报告作为实施与交接入口，保留原始审查快照及红色证据。
目标、非目标、兼容性和阶段依赖沿用上文；每阶段完成后记录实际验证，不以问题列表关闭代替行为验收。

| 阶段 | 状态 | 剩余事项 |
|---|---|---|
| S0 | 已核对 | 既有报告和文档入口、原有缓存及 data 保留；整改起点为 f69bb0ae |
| S1 | 完成 | 三项正式回归及报告重试；阶段 Debug 8/8，最终全量和内存专项覆盖 |
| S2 | 完成 | 初次 5/7，旧续预算用例修正后相关 3/3；真实阻塞 Probe 覆盖有界返回、保留监听资源及新代重启 |
| S3 | 完成 | 各跳记录集中迁移、锁外预留释放及未绑定叶节点回滚；阶段 Debug 6/6，最终补齐可变完成捕获的独立尾部保活 |
| S4 | 完成 | 集合槽位及取消责任、共享状态和容量校验、绑定/进度/候选结果规则；阶段 Debug 8/8 |
| S5 | 完成 | 四线程/八项队列和同实例去重、控制通道、公共进程政策和 Model 合同；阶段 Debug 10/10，最终消费者及依赖门禁通过 |
| S6 | 常规验收通过，TSan 部分受限 | Debug/Release 全量各 107/107；最终 Release 消费者 83/83，ASan/UBSan 13/13；最后两个 Job 目标三配置各 2/2；TSan 核心 3/3，依赖 bthread 的四目标未通过 |

### 实现与行为证据

| 项目 | 当前实现及维护入口 | 正式行为证据 |
|---|---|---|
| R01 | ExecutionTracker 分别维护本机 Drained 和上游接管；失败后台重试，未确认记录不可淘汰。节点分别保留上游确认和插件主动报告，覆盖先查询后报告的竞争 | 失败报告占满容量拒绝新准入；确认后复用；只重试事实；无字节借用仍阻止提前关通道；查询先确认后迟到报告取得确认 |
| R02 | PluginCatalog 先拒绝 retired 冲突，预备返回值、受影响发布桶及容器节点后提交；拒绝和准备失败不修改原目录 | 旧 UUID 冲突后新 endpoint 实例、路由和信用保留；旧预留释放不修改新实例 |
| R03 | HostApp 重试分配独立 Transition，并发等待者只读对应尝试结果 | 第一次未排空失败后再次停止，第二个等待者必须等执行器析构屏障释放 |
| R04 | PlatformGeneration 拥有收尾线程和首次绝对期限；节点、控制、数据、代理沿用同期限，超期保留整代；PluginHostGeneration 拥有通信收尾 | 真实阻塞 Probe 下停止期限内返回 false、禁止重启、保留监听对象，解除阻塞后排空并启动新代；三角色回滚和通信尾部回归 |
| R05 | Binding/LocalTask 拥有迁移和资源领取；完成捕获先准备后接管，保活覆盖可变完成函数移出捕获；TaskTree 提供未绑定叶回滚 | 根/子信用不因未知退出提前释放、迟到未启动证明归还；捕获准备抛异常仍交付一次失败且不预留；Job 超时后 Stop 等真实通信尾部 |
| R06 | CallBatch 每槽维护阶段、结果和保留字节；父会话拥有取消闭包，异步回复只保活 Replies，锁外消费/析构 | 既有 29 项 Workflow 行为及声学工作流消费者；首错、窗口、乱序、惰性消费、晚回复和取消 |
| R07 | PluginRuntime 核对注入机制共享对象、实际容量及冻结能力，准入只接受完整绑定；仍允许正式 Compute/Workflow 机制组合 | 错误对象或容量拒绝；完整/缺失绑定、Compute-only/Workflow-only/混合消费者，正式两进程运行 |
| R08 | contracts 单点维护进度非空/128 字节规则，作者上下文与账本复用 | 0、128、129 字节阶段以及完成数边界；版本由账本生成 |
| R09 | ExecutorResultPolicy 统一候选输出预算、消息和诊断；PluginRuntime 仍独占最终发布/回执/取消竞争 | Compute/Workflow 候选失败一致；结果超限、有限诊断、schema/数据发布、迟到结果不覆盖终态 |
| R10 | 四线程、八排队、同实例去重和最早观察选择；endpoint + UUID 缓存控制客户端，RPC 锁外运行 | 慢实例四任务不占据全部线程、快实例继续收敛；主动退出报告后旧查询仍阻止停止 Join 越过期限；复用/退休不销毁借用，旧 UUID 不进入新缓存 |
| R11 | PluginProcessMain 单点维护公共配置混用与运行政策；ModelContract 单点维护操作和 schema；具体 Main 保留加载和检查模式 | 配置合同、Model 包/执行器/真实动态库进程；声学同实例、分操作、远端三拓扑及组件包 |
| R12 | AGENTS、Model README 和节点服务注释同步 RPC v7/schema 7；现行 architecture 与模块 README 描述新所有权和停止合同 | 两模式实际依赖门禁、消费者隔离、现行文档与接口核对 |

### 最终验证与限制

完整命令、配置、各批次结果及失败修复说明见 [本轮验证记录](../verification.md#2026-10-11platform--plugins-架构整改)。
日志位于 `build/reviews/platform-plugins-2026-10-11/`，不作为待提交源码：

- Debug 全量最终 107/107，215.88 秒：`accepted-debug-tests-recheck.log`。
- Release 全量 107/107，111.91 秒，静态检查修正后受影响消费者 83/83：
  `accepted-release-tests.log`、`accepted-release-consumers.log`。
- ASan/UBSan 最终 13/13，19.12 秒：`accepted-asan-recheck.log`；最后两个 Job 消费者三配置各 2/2：`final-*-last.log`。
- 两模式依赖门禁：`final-*-dependencies.log`；全部改动手写文件格式及最后 diff 检查通过。
- LLVM 18 tidy 首次分析 31 个改动单元发现 8 项阻断；捕获准备、optional 借用和测试辅助头问题修复后复验。
  原日志 `final-tidy.log` 保留，最终受影响及补回归的 9 个单元复验通过，见 `accepted-tidy.log`。
- TSan Runtime/ComputeRuntime/TaskTree 核心 3/3：`tsan-core-recheck.log`。
  Workflow、Host、NodeExecutionService、TaskCoordinator 四目标未通过，见 `final-tsan.log`。
  当前 brpc/bthread 未完整插桩，诊断包含依赖任务队列及 bthread::Mutex 内的目录访问；
  精确筛选节点生命周期仍出现相应目录诊断，见 `tsan-native-lifecycle.log`。
  已核对生产目录使用同一同步边界，但当前配置不能区分同步不可见与真实竞争，不宣告全链并发验证通过，不增加抑制。

首次两模式全量均为 105/107，暴露可变完成捕获提前释放、查询先接管导致插件迟到报告无法取得确认。
两个正确性闭环已实现正式回归；JobService、TaskCoordinator、NodeExecutionService 三目标连续十轮通过。
最后的捕获准备失败回归也实际验证了分配/复制异常前的完成权保留，不仅依赖正常路径。

剩余验证事项：在匹配的完整插桩 brpc/bthread 环境完成四个目标的 TSan 验证；生产规模吞吐/多慢节点故障矩阵、
aarch64 和多机实网未覆盖。同实例阻塞仅占一线程，多实例同时阻塞仍受四线程上限约束，未给出未经测量的吞吐结论。
本次实现范围已落地，常规验收完成；上述限制保留，不把专项失败当作通过。本轮按 S1–S6 分阶段提交，未推送、发布或部署，原有 data 和离线缓存保留。

### 分阶段提交与独立快照验证

用户要求按阶段 commit 后，将共享文件拆为连续的完整行为，生产源码保持最终版本，暂存区只接收当前阶段。
从整改起点导出独立源码目录，以同一 Debug Conan toolchain 编译各阶段快照；
已验证输入与实际暂存内容逐文件一致。共享 CMake、模块文档、接口、实现和测试随阶段同步。

| 阶段 | 提交 | 独立快照结果与日志 |
|---|---|---|
| S1 | `cc7667a4` 修复退出确认、登记拒绝与停止重试 | 编译通过，5/5；commit-s1-validation.log |
| S2 | `4a2b3b6d` 统一整代所有权与首次停止期限 | 编译通过，6/6；commit-s2-validation.log |
| S3 | `c7b29e23` 封装各跳绑定迁移与资源接管 | 编译通过，5/5；commit-s3-validation.log |
| S4 | `ce04b6d2` 收拢工作流状态及共同执行规则 | 编译通过，6/6；commit-s4-validation.log |
| S5 | `400e18ba` 收敛事实观察、控制通道与进程政策 | 正式程序及消费者编译通过，8/8；commit-s5-validation-final.log |
| S6 | 本节所在的文档提交 | 补充提交证据、保留完整验收及限制；git diff --check |

日志仍位于本轮忽略的 build 目录。各阶段选择及实际命令见 [验证约定](../verification.md#分阶段提交的追加验证)。
S5 首次隔离构建遗漏环境夹具，第二次遗漏结果消费者，声学三拓扑两批均失败；补齐测试声明的两个正式
BUILD_TARGETS 后 8/8 通过。两批失败输出保留于 `commit-s5-validation.log` 和 `commit-s5-validation-recheck.log`，
没有改动生产源码或把缺少测试辅助程序的输出当作通过。
