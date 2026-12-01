# 插件公共框架

作者入口是拥有发布属性、资源与唯一 Execute 实现的 Plugin 实体，以及统一 PluginExecutionContext；不暴露 RPC、数据库、账本或线程实现。
作者接口独立编译 Plugin 的属性合同与上下文实现，具体插件不需要链接执行运行库。

| 目录 | 职责 |
|---|---|
| api | Plugin、PluginExecutionConfig 与统一执行上下文；实体发布属性、初始化和排空合同独立编译 |
| application | PluginHostApp 协调启动/停止，PluginHostGeneration 拥有本代资源和整代收尾；PreparePluginInstance 接纳完整实体接口与唯一有效配置；真实任务客户端和登记由整代直接拥有，入站端点维护完整服务组就绪 |
| delivery | PluginTaskDelivery、PluginRuntimeRpc 与 PluginTaskRpcBinding 维护输入交付、结果确认和公共 RPC 协议适配 |
| input | JSON 解析与后台原始输入快照分别为可选窄目标，不进入核心运行库 |
| execution | PluginRuntime 统一授权及结果；ExecutionRuntime 维护排队、原生线程、期限和真实尾部；ChildCallSession 维护当前栈的子调用窗口 |
| registration | RegistrationSession 维护 Begin/Commit、准确会话续租、失租恢复及注销，PreparePluginRegistration 一次准备不可变实例声明 |

具体 Main 维护实体创建规则和各自输入边界：声学与 Model 均读取每个进程的实例 YAML，正式 CLI 仅保留配置路径和检查模式。
inspect/verify 及声学的 describe_config 由具体 Main 提供，公共服务启动归 PluginProcessMain。
公共服务入口统一传输预算、日志/信号、退出保障和启动/停止顺序，不扫描或启动其他插件。
SIGTERM 通过 brpc 的 `graceful_quit_on_sigterm` 配置进入同一退出状态；服务装配前首次调用
`IsAskedToQuit()` 安装原生处理器，启动期间收到的退出请求保留到宿主停止流程。
PluginLaunchOptions 提供实例选择和算法资源策略；宿主根据组件及实例派生日志和缓存路径。
正式宿主自行生成业务 UUID，并从操作系统采集 PID 与原始 start_ticks，随登记冻结到实例广告。
watchdog 对自建进程保有 Process 对象，对接管进程通过原生身份和相同 PID/tick 观察；从执行节点 local 投影匹配本次进程并确认登记。
宿主异步维护 RegistrationSession；会话票据只由 Platform 目录产生，watchdog 不参与登记授权。
宿主不接收初始 UUID 注入，也不向父进程发送 READY。
RunPluginMain 创建受管流程，RunPluginProcess 从命令借用该上下文；Prepare 后发布共用 DescribePluginInstance 的真实描述，
初始化完成后发布业务 UUID。受管初始化授权、console、运行记录与控制端口由基础能力维护，不改变登记授权或公共 RPC。
普通前台模式保留异步登记行为。就绪观察失败仍在 HostProcessExitGuard 有效期内
执行整代停止，不把就绪通知失败当作算法或通信已经退出。
ReadPluginLaunchOptions 读取实例名、endpoint、platform_endpoint 与 logging.level/console。
专属部署字段与操作选择规则由具体插件读取。
PluginProcessOptions 只保存一份 endpoint，PluginTaskEndpoint 用它监听，PluginHostGeneration 用同一值登记；
地址校验集中在 ValidatePluginProcessOptions，拒绝通配地址和动态端口，不增加本机接入限制。
旧 listen_endpoint/advertise_endpoint 明确拒绝；必须配置 endpoint，不回退到旧字段。
Acoustic 通过 PluginDataDirectory 获取实例数据根，并管理 input_snapshots/。默认数据根为 data/plugins/acoustic，
自定义声学与 Model 实例保持按组件和实例名隔离。宿主内部使用同一规则派生 cache/，日志按组件和实例名定位，
静态身份库固定为安装根下 data/db/plugin.db。旧 YAML 路径字段明确拒绝，内部 Options 仍支持测试注入。
具体进程自行读取专属部署字段。Reader 仅解析，正常启动由 App 在全部覆盖完成后验证最终配置；
独立 describe/check 输出入口验证最终候选。App 构造通过后才初始化日志。
Plugin 的不可变属性包括 PluginContract、展示名和 PluginPublishedLimits；合同只维护 release 与完整操作，
发布上限允许实例配置降低，实时占用由运行账本维护。PreparePluginInstance 在资源初始化前核对完整合同与
有效预算，并建立唯一 PluginInstanceConfiguration.execution。作者初始化只借用 execution.author 中的有效配置。
每条 EnabledOperation 已包含
完整操作、编码和实际输入/结果字节上限，Runtime 不再关联定义表与能力表。
PluginAdvertisement 仅从实体属性与有效配置生成登记/展示投影；Runtime 与流池直接消费有效配置，
HostStatus 不保存第二份 policy。远端目录独立接纳网络输入。
Model 可按机器资源用 max_running 降低包并发，排队和输入/结果容量继承模型包合同。
max_running 由各具体 Main 从同一份 YAML 快照读取并受发布容量约束，公共读取器不定义并发策略。
RPC 线程、登记心跳、停止期限、会话、集合及缓存额度由宿主内部配置维护。
未列出的配置字段不读取；旧策略字段不会改变代码默认值，应从部署文件中删除以保持含义清晰。

input 的 `ParseJsonInput` 与 `InputSnapshotWriter` 分别编入 `dcp_plugin_json_input`、
`dcp_plugin_input_snapshot`，具体插件按需显式链接。前者通过 nlohmann/json 解析回调仅构建一次 JSON，
统一语法、嵌套、取消和截止边界，不解释业务字段；后者有界拥有 JSON/protobuf/Binary 原始正文
并异步原子写入，支持额度、保留期和停止排空，不依赖声学配置或算法。核心运行库不公开传播 JSON
或快照加密依赖。具体 Plugin 直接拥有写入器和线程池等资源，通过 InitializeResources 初始化、
DrainResourcesUntil 排空。Generation 先拥有实体再初始化；部分失败或抛出也保留实体并按首次期限清理。
Runtime 在算法、请求捕获和退出报告排空后，Generation 才调用实体排空；失败保留整代。
公共支持不会自动改变 Model ABI 的原始参数或启动额外 IO 线程。

PluginRuntimeRpc 提供准确实例的 CancelExecution/QueryExecutionState；PluginTaskDelivery 接收执行节点直接指派的输入流，先预留运行资源，
输入长度仅从建流 RPC attachment 中的 PayloadHeader 解析，正文只发送字节和完成标记；完整接收后才向本机节点领取一次执行权。结果沿同一流交付，ReportTaskResult 只确认有限元数据。
丢失确认查询原任务，不重执行。单个拥有线程串行查询/报告，通信与待确认记录有界，满额拒绝新任务接纳。
执行节点直接调用插件 ExecuteTask 交付任务，插件先核对冻结合同并预留本地输入和执行记录。
执行授权响应丢失只查询原 taskId、插件实例与节点，
仅 AUTHORIZED 投递状态才在原预算扣除总耗时后继续同一已准备任务，不重新领取执行权或计算。
停止接纳后保留既有结果确认通道至真实尾部结束；普通 ACK/closed 只推进对应投递事实。
PluginTaskDelivery 从派发任务及唯一输入头建立 TaskStreamContract；长度是已解析头缓存，输入和结果上限来自当前启用操作的固定配置。
TaskStream::Accept 按值接收 TaskStreamExecutorCallbacks，execute 拥有准备任务；拒绝发生在正文接收之前。
resultReady 保存原编码报告及最多一份后续发送失败报告；观察成功早于实际发送，缺少 ACK 不能抹去原报告。
节点严格确认实际接管的一份，明确拒绝才切换候选，响应不确定仍查询原任务；不重发正文或计算。
resultConfirmed 推进有限结果确认，closed 只推进通信关闭。
角色快照保留到真实关闭和活跃发送/回调尾部，锁外释放后才归还排空计数；持有已关闭 Session 不会保留这些捕获。
RESULT_RECEIVED 可恢复丢失确认，AUTHORIZED 或通信关闭不证明完整接管，也不触发自动计算重放。
已接管结果的元数据确认独立于计算期限，继续占用有界槽位直到确认或宿主停止期限；不重发正文或执行。

ExecutionRuntime 保留有界队列、原生线程、期限通知和真实返回尾部；ChildCallSession 只保留当前执行栈的调用窗口，
等待归还插件本地活动额度，恢复前重新取得；初始执行和恢复共用同代唯一 RuntimeActivity。
初始执行与子调用恢复进入同一 FIFO 就绪队列；监控线程按 RuntimeActivity 非阻塞领取的额度推进，不用运行记录数再次限流。
未取得初始额度的任务不创建业务等待线程，父任务取得恢复额度后继续原线程。RuntimeAdmission 维护共享会话和输入，ExecutionTracker
分别记录取消、最终结果、Returned 与 Drained。超时和完成通知不证明实际资源已经退出。
ExecutionTracker 直接维护账本与报告线程；ExecutionExitLease 共享持有账本对象，实际资源释放后才确认 Drained。
PluginRuntime 请求和 ExecutionRuntime 调用各自使用 RuntimeDrain 租约等待真实尾部；成员逆序释放保证
完成捕获、输入及执行退出报告先结束，最后归还排空租约。该租约不代替准入、活动信用或执行状态账本。

ExecutionRuntime 在 Finish 完成边界统一规范化作者候选，PluginRuntime 从冻结操作建立编码和实际回执并提交唯一终态，
再交付同一结果。发布期间取消与最终提交在账本同步边界内竞争，迟到成功不覆盖取消。
候选结果规则：成功字节受当前操作固定结果上限限制，诊断超额释放，消息保留至多4KiB。
正式 PluginRuntime 共享拥有一个完整 Plugin，直接调用同一实体的 Execute，
为实际启用操作建立同一运行机制。它建立唯一会话准入、本地计算门禁和执行账本；
每操作实际结果上限直接来自 PluginExecutionConfig。共享拥有实体保证超期真实线程仍保活其资源和动态库。机制消费者测试直接验证内部对象，不构成另一套正式实例入口；
统一入口只接纳完整任务绑定。
作者进度由上下文接纳非空、128字节阶段名及完成量；账本只维护记录、终态和版本。
ChildCallSession 协调子输入交付、来源保活、取消复核与结果获取；codec、准备及消费仍在父执行活动期间。
零字节子调用同样持有父退出租约，完成通知之后的通信捕获仍参与排空。

PluginHostApp 串行协调每次启动/停止尝试，PluginHostGeneration 完整拥有装配和收尾资源。
Generation 直接拥有 TaskInvocationClient 与 RegistrationSession，明确业务准入、报告及登记的不同停止阶段。
PluginTaskEndpoint 一次接纳监听配置，拥有 Delivery、RPC 和 Server；只有监听和确认线程都可用才进入 Ready，
部分启动失败继续保留已建立的服务，直到本代实际收尾。
先使任务服务 Ready，再申请登记票据并提交完整实例声明；Begin 不发布路由，Commit 成功后才可被选择。
本机 PluginDirectory 接受本次会话后，其快照由 Platform 投影供启动确认。
待提交票据固定 10 秒有效；仅在待提交会话仍有效时，同 attempt 重试复用原票据且不刷新期限。
过期记录删除后，同一 attempt 可重新 Begin 获得新票据，原票据仍然无效；不保留永久 attempt 历史。
已有有效会话不允许被另一登记抢占。
同票据同声明重提只恢复原接纳结果，不续租、不重置信用，响应丢失时可安全确认原提交。

先关闭准入与来源，排空执行、请求及报告，再排空 Plugin 自有资源、结果确认和出站通信，最后停止登记与 Server。
登记停止主动 Close 当前准确会话；请求失败不伪造注销成功，远端依靠原租约失效清理。
异常退出后同端点新进程可能等待旧租约失效，默认期限为最后一次心跳后 15 秒。
失败保留整代、拒绝重启，重复停止不延长首次期限；析构未排空时在组件析构之前失败退出。
状态、取消和真实退出能力保留到对应排空阶段结束，正式 Main 继续使用 HostProcessExitGuard。
共用 TaskStream 由 HostGeneration 直接关闭/排空，PluginRuntimeRpc 不管理该生命周期。
任务交付、运行时、结果报告和通信收尾继续使用首次停止的同一个绝对期限，后续 Stop 不刷新预算。
退出账本分别维护本机 Drained 与上游接管确认；确认失败保留事实并重试，未确认事实占满容量时拒绝新准入。
运行时确认报告排空后，整代所有者才关闭报告通道；确认不等待控制端整树回收。

同一 Plugin 实体只有 Execute，内部可以直接计算或发起子调用。每次干净重启通过 PluginCreator 创建新实体；登记复用冻结声明，续租携带当前 sessionId。
失租后重新 Begin/Commit，不能复用已撤销票据；同进程恢复沿用未归还信用，不重放业务计算。
目录不永久封禁历史 UUID，旧消息通过会话匹配隔离，仍存活的进程可以建立新会话。
实际 operations 子集决定可调用操作与固定字节上限，所有操作共用同一机制。
所有注册操作均可作为根入口或有效父任务的子调用，同插件与跨插件遵循同一准入规则。
未注册的业务步骤属于插件内部实现，不作为可路由操作；跨插件调用不需要依赖授权配置。
登记协议保留原 visibility 字段编号但不再读写该字段；旧宿主要求该字段，Platform 与插件须使用一致的新合同重新构建。
公共 RPC 使用固定服务名，版本仅在接入握手双向校验；v18在v17操作输出集合与本次输出选择基础上追加CBOR编码，保留Begin/Commit与Close登记会话，Platform与插件同步重编切换。
本机诊断使用所属对象的必要快照。
显式包含 <dcp/plugin/Workflow.h> 后可用 PluginExecutionContext::ForPlugin(std::string_view) 获取子调用入口。
入口拥有逻辑插件 ID、借用当前上下文，Call(operation, rawParams) 支持单次、集合和惰性窗口。
业务自己编解码，输入所有权、结果索引、窗口额度及失败策略保持；句柄不得跨线程或越过 Execute 返回。
普通、集合与惰性调用只继承父执行期限；各子操作使用自身固定结果上限，不继承父结果限制，也不提供按次覆盖参数。CallOptions 只控制窗口与失败策略。
惰性准备直接返回原始正文；准备、排队和窗口等待消耗同一父期限，不创建默认的子调用执行窗口。
期限结束可以完成失败通知，真实子调用和通信捕获仍按既有排空合同释放。
上下文提供 Runtime 赋予的 taskId/rootTaskId，只用于业务溯源；算法输入不包含任务授权身份。
惰性消费返回 CallSummary（vector<CallItemSummary> 的语义别名），按原索引保存回执、失败或未派发状态。
API 在调用消费者前保存本项原回执与执行继续事实，再返回最终摘要；Runtime 在数量校验后建立唯一完整摘要集合，
不在作者接口重复创建 count 维结果向量。窗口内准备、通信、消费及结果额度仍由 CallBatch 维护。
原生 describe_config 保留 enabled_operations 名单，effective_operations 逐项输出实际输入/结果上限；
旧 limits 与 max_result_size 汇总所有启用操作的最大值，不以首操作代表完整实例。
受管进程通用层只比较显式 declaredName 与启动记录名称；插件宿主在发布原生描述时提供本代实例名称。
消费者可以只读或移动结果；每项消费返回后，运行时先销毁剩余正文，再归还该项窗口结果额度，
不要求等待整窗返回。消费者移走的正文由其自行管理。普通集合仍保留完整结果并累计计算总额度。
CallBatch 维护提交/完成、结果槽位与真实字节预算；异步回复只持有独立回复状态。
取消闭包由父会话独占，避免“取消闭包→客户端Call→回复回调→集合”的拥有环；消费及捕获释放在锁外。
上下文不能跨线程共享，不得持有业务锁跨 Call；等待与恢复保持同一原生线程上的执行栈。

公共值合同来自 contracts；PluginRuntime 根据冻结操作建立输出编码并提供实际实例回执。
RPC 编码失败作为传输事实报告，不改变已提交的业务结果。TaskInvocationClient 共享子调用与退出报告账本，
停止先 CloseInvocations，保留报告通道直到执行尾部退出，再 Close 全部通信并确认排空。
子调用 Call 直接拥有业务 done；Source 完成回调只持有 Call，通知后保持业务捕获，Permit 在捕获析构后最后归还。
握手返回完整合同或失败，由 BindContract 核对原请求约束并安装；通信和算法运行时各自等待真实尾部。

PluginTaskRpcBinding 只依赖公共 RPC 合同，分别绑定 PluginTaskService 的 ClaimExecution/QueryTaskDelivery、
WorkflowService 的 InvokeChildStream/CancelChild 和 ExecutionReportService 的 ReportExecutionState，接收方为本机节点 UUID。
执行权领取与控制侧 ConfirmTaskBinding 采用独立方法，公共客户端逐项验证服务、方法及请求/响应。
共同通信账本归 transport，
本地正文载荷及文件缓存归 infra/payload、infra/storage；插件不包含/链接 Platform 内部协议或 RPC 支持。
宿主收尾读取必要订阅与通信快照，观测不修改任务、调度或退出事实。

PluginExecutionContext 的子调用描述只拥有逻辑操作和输入字节，不能伪造缺版本的 PluginRelease。
控制端以根冻结表选择完整发布；ExecutionRequest 仅用于已选择的实际执行。

PreparePluginRegistration 在装配边界编码宿主已接纳的完整实例广告，提供 Begin、提交、续租及 Close 的通信端口。
RegistrationSession 拥有当前 attempt、sessionId 和登记状态；心跳与注销精确匹配 endpoint、instanceId、sessionId。
单次通信仍有独立 Channel/Controller 和有界期限，不重放业务；旧会话完成不能改写新会话。
登记的通信成功与远端接受分别表达；并发启动/停止只观察本次代次的完成。
执行授权端口空值表示成功、非空携带失败，且只能缩短原期限；响应丢失仅查询原授权，不能刷新期限或重执行。

统一运行时只保存一份 PluginExecutionConfig，登记广告按需投影，不反向作为实例配置。
内部 `PluginContextPorts::TaskIdentity` 只向作者上下文提供根/当前任务关联。节点、插件和控制授权绑定由机制维护。
准备与正文移交使用有效领域对象；与来源无关的临时字段不保存到长期 Request。

本代配置在 PluginRuntime 接纳后由共享不可变 PluginInstanceConfiguration 持有；执行机制和子调用预算共享
同一来源，不逐字段复制并发、排队、内存和期限。独立机制测试也须冻结自己的配置值。
活动额度归还在门禁锁外通知调度器，通知只弱引用运行时；让出与真实捕获析构均在运行时锁外归还。
恢复等待仍在原业务线程采样不透明停止查询，不轮询争抢计算额度。取消后的有界清理通道保持独立。
