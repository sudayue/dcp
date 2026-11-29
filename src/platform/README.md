# Platform — 统一平台节点

一个 dcp_platform 程序支持 combined/control/execution；算法始终在独立插件进程中执行。
进程入口在配置读取前启用 brpc 的 graceful_quit_on_sigterm 并安装原生退出处理器；SIGINT/SIGTERM
共用退出请求，实际停止与资源排空仍由 PlatformApp 按依赖顺序完成。
PlatformOptions 的角色能力规则同时用于配置校验与 PlatformApp 装配。
实例 YAML 开放角色、地址、允许的插件端点主机选择及 platform.invocation_timeout。
invocation_timeout 使用整数秒，默认 1800（30 分钟），范围 1 至 2147483；控制能力从完整正文交付起建立 HTTP / Job 总期限，
排队、调度、计算和完整结果提交均消耗该期限。纯 execution 不使用此期限，修改后重启生效。
控制角色的临时输入缓存、运维投影和日志分别固定为安装根下 data/cache、data/platform_runtime_v15.db、logs/platform.log。
同步结果以热内存或临时冷文件接收，完整后直接移交 HTTP；不建立持久化结果仓库或独立下载入口。
纯 execution 只中转任务流，不创建控制缓存、不校验缓存专属配置；已有控制缓存保留至下次 control/combined 启动时清理。
加载器不读取旧路径字段；内部 Options 保留装配及测试隔离所需的路径注入。
除同步调用总期限外，其他期限、心跳、清理、诊断长度、接纳与存储额度采用代码中的固定策略，不从 YAML 读取。
正文与结果等独立资源限额继续生效；移除 YAML 覆盖入口不会移除这些容量约束。

| 目录 | 维护入口与职责 |
|---|---|
| application | PlatformApp 串行生命周期；PlatformGeneration 拥有整代资源，ControlRuntime/PlatformExecutionRuntime 封装角色能力 |
| job | JobTable/Registry/Service/Executor 与完整内存结果交接，单向依赖 Task |
| task | TaskTree/Coordinator 统一根/子目标选择和退出跟踪，拥有任务发布及协议适配 |
| node | NodeDirectory 的纯值规则，NodeService 的同步/租约，NodeSession 的登记恢复和完整报告 |
| execution | NodeExecutionService 的绑定、直接交付/一次执行权、结果确认及真实退出；PluginDirectory/Service 管理本机插件实例 |
| api | HttpServer/HttpGateway 处理 HTTP v4，直接读取各职责的只读快照 |
| projection | NodeProjection 消费完整节点快照并重试 RuntimeDb 运维写入，数据库不参与调度 |

北向 HTTP 使用独立 brpc HTTP Server，与内部 RPC 保持两端口和各自监听生命周期。
ControlRuntime 拥有 HttpGateway 和后构造、先析构的 HttpServer；Server 按值保存借用 Gateway 的处理器；
空服务 Proto 仅在 api/protocol 适配层用于注册，Gateway 只处理业务值与 JSON。
采用 brpc 1.18 普通服务注册和渐进接收，不增加协议代理。HTTP Server 只登记 api 的 default_method 入口，
DCP 按原始 URL 分派，全部入口统一位于 /api/dcp/v4/，就绪探针为 /api/dcp/v4/status，不使用 REST 映射。
请求头阶段分别接纳计算、插件目录和详情、指标，默认上限为 32、4、32。完整接收后才交付业务，探针独立处理。
公开操作由一次同步 POST 返回原始正文，旧 Job 查询/结果/取消 HTTP 路由退役。
计算许可覆盖接收、Job 等待、完整结果准备及实际发送尾部。输入移入 Job 后归还 HTTP 正文字节预留。
目录、指标等已接纳的普通响应与完整结果共用正文发送所有权；IOBuf 在 socket 写入队列的最后引用释放后，
才释放正文并归还入口许可。冷输入与冷结果使用独立的临时文件缓存。
正文接收绝对期限固定为 60 秒，从请求头进入 DCP 起算。
两个 Server 共享进程 bthread 调度，rpc_threads 仅为提示，HTTP Server 不另行增加工作线程提示。
北向单正文硬上限 4 MiB；已知长度头阶段校验并预留声明长度，chunked 按实际增量申请 256 MiB 共享逻辑正文预算。
预算覆盖接收预留与 DCP 正文处理尾部，不含 brpc/socket 缓冲或字符串扩容暂态，不构成进程 RSS 硬上限。
Platform 和插件进程的 max_body_size 统一为 4 MiB；内部正文按 1 MiB 独立 Stream 消息传输，
节点目录通过 ReportPluginsChunk 分块，完整接收后一次更新。旧全量上报入口退出，控制和执行节点须同步升级。
HTTP 仍渐进接收，以在完整收包前执行分组准入、共享预算和接收绝对期限；全局单消息上限不能代替这些职责。
接收默认绝对期限 60 秒，持续收到数据不延长；超限、接收超时或停止不提交部分正文。
原始正文直接构建并移动交付，无新增业务解析或格式转换；业务期限完整接收后起算。完整结果按长度上限准备，使用标准 Content-Length 返回。
完整结果正文由 IOBuf 保留至真实发送尾部，停止等待实际资源排空。
插件目录每次最多 256 个 profile，响应正文最多 16 MiB，超限返回 503，不发送部分目录。
详情按 plugin_id 在聚合时筛选，构造后正文由 IOBuf 保留到实际发送结束。

JobService 通过 NodeService.PrepareRoot 冻结版本、默认操作合同、根结果上限及绝对期限。
Job 原子接纳元数据和一次结果接收责任后复核目录、接纳任务树并入队；结果声明到达后，
按实际长度校验并建立接收缓冲。Job 单向调用 TaskCoordinator，Task 不引用 Job 请求类型。
根/子任务仍共用目标绑定入口，执行资源保持到准确退出及本地传输尾部真正结束。
完整根结果与编码、长度、实际回执和代次核对后，在同一把锁内发布成功及正文；
HTTP 移动接管原正文，冷文件分块读取；热结果在持续背压时可降冷。结果不保存 SQLite 留存索引。
成功及失败只保留有界观察元数据，正文由消费者持有至发送完成；未移交正文在调用结束时释放。
实际执行退出仍经带准确来源的 ReportExecutionState 维护，逻辑成功或 HTTP 回调不代替退出证明。

TaskExecutionPort是接管本地载荷的单个函数端口。TaskPublication统一本地与远端派发及子流准备，combined经端口调用ExecutionPublication；
control 通过 NodeExecutionClient 的正式 PublishTask 发往节点，根/子任务都使用同一发布和完整结果机制。
端口接收目标、BoundExecution、结果接收工厂和完成回调。BoundExecution 组合首次 Assignment、Payload 与本地期限。
TaskTree 维护任务关联、父子关系、冻结发布、操作和期限；Coordinator 绑定记录维护目的地、固定实例能力与资源事实，流调用缓存已解析的唯一输入头长度。
Task 接纳只接收根标识和 RootTaskAdmission（requestId、冻结选择、期限、输入长度），不接收 PreparedRootCall。
根执行接收正文与 RootExecutionCallbacks，从已接纳记录取得合同。根子任务统一 ReserveNode，在同一目录锁内按输入和存活会话容量冻结实例、槽位及其固定操作配置；
结果不继承父上限，不参与实例预算筛选。平台存储及子调用集合按真实字节独立接纳结果。
RPC 首次下发 TaskAssignment 只含选择、绑定、关联及剩余期限；输入长度只在建流附件 PayloadHeader 中声明。
完整接收后领取执行权使用 TaskReference；HTTP v4、Model ABI 和正文格式保持。
流请求、已绑定合同和角色回调分别表达；控制端准备完整 TaskStreamContract，远端子代理保留
TaskStreamChildRequest。握手按值返回合同或失败，适配器通过 BindContract 冻结合同后确认正文开放，
不回写调用方的上下文。
控制到执行节点、执行节点到插件的中转握手都校验应答剩余值不超过实际发出窗口，
并在正文开放前经 BindHandshakeContract 收紧同一会话合同；零值、扩大窗口或本跳耗时耗尽均不继续发送正文。
Source/Executor/Relay 回调组持有业务捕获至本端或两端真实关闭尾部；业务通知以独立完成标记领取一次责任，
不以清空回调提前释放捕获。完整结果确认与算法退出仍分别维护。
执行节点向插件 ExecuteTask 直接交付，完整接收后插件以 TaskReference 领取一次执行权。
没有等待领取队列或 Fetch 接口。ClaimExecution 应答丢失只查询原 AUTHORIZED 事实，不重新交付或执行。
本机准备直接返回完整任务句柄或失败，不借完成回调返回同步拒绝。固定绑定必须先由控制节点确认；
句柄、合同与记录的可分配字段在发布前建立，账本插入成功后只提交无异常的派发状态与信用计数。
本跳 Prepared/Forwarded/Completed 完成权与 BeginDelivery 在同一账本锁维护；失败不发布半完成记录，
句柄真实释放才报告传输尾部。结果原报告确认、执行授权、逻辑终态和真实退出继续分别维护。
投递记录只保存有限元数据和通信端口，Prepared/Receiving/Authorized/ResultReceived/Reported/Cancelled
与业务终态及真实退出分别维护。流完成不再次调用自己的取消端口，避免拒绝回复被提前断流覆盖。
授权后失联不自动重投；结果确认丢失查询原任务，迟到回报不改写已有终态。
ControlRuntime直接拥有节点、正式任务发布、任务协调、Job和HTTP组件；完整构造后通过 ConfigureNodeNotifications
装配目录通知。该入口始终保留报告清理与通道退役，再绑定可选投影回调；重复装配只替换投影回调。
PlatformGeneration 唯一拥有投影线程与连接，先停止投影归还目录借用；目录通知源停止后再允许通知接收者析构。
PlatformExecutionRuntime 拥有插件、本机执行和节点会话。
能力内部组件在构造时完整建立。PlatformGeneration 用 variant 只拥有一个完整角色；combined 在同一对象中
组合执行、控制和共享 RPC，构造时绑定本地端口。远端控制绑定整体拥有通信目标及客户端，
回调借用具体服务或所属能力，不持有整代组件清单。
combined 的本地会话也在启动前建立，插件变化通知直接使用同代稳定会话，不再晚绑定原子指针。
完整角色建立后才注册 RPC，部分注册失败时仍由整代保活。combined 的共享服务组合两个单继承适配器并单次注册；
CombinedTaskRpc在独立窄协议目标中按来源选择正式协议处理器；Generation不解释协议字段，权限、状态和业务仍由所属组件维护。
PlatformGeneration 分别完整表达三角色启动与排空顺序，关闭准入并按依赖排空 Job、真实执行、RPC/HTTP 和客户端尾部，
投影在排空开始时停止，会话和目录在通信排空后停止；不以零散的能力判空决定生命周期，缺失能力的查询仍返回既有默认值。
Close 只关闭北向及本机执行准入；Stop 另行关闭任务树、数据和代理准入，退出报告在实际执行排空前保持可用。
整代首次 Stop 建立绝对期限，业务、通信、HTTP 和会话收尾共用该期限。
阻塞收尾由整代拥有线程，超期保留线程及被借用组件；后续 Stop 观察同一收尾或复核已退出事实，不刷新预算。
NodeSession 接收完整拥有型插件广告读取端口，远端 NodeControlClient 只适配通信，不再维护另一套会话。
节点变更通知 NodeProjection 重新取得最新快照；投影失败、阻塞和重试不回滚登记或占用目录锁。
PlatformApp、NodeSession、NodeProjection 和 ExecutionControlChannels 直接维护各自的私有状态；
通信客户端仍在实现侧隔离协议依赖，异步调用通过实际共享状态保持资源至回调结束。

启动/停止串行，失败回滚保留未排空整代，关闭新准入并拒绝重启；停止中保留取消、状态与退出报告接口。
节点与插件替换按 endpoint+UUID 隔离，重新登记不重放计算。协议为 HTTP v4/RPC。
插件主动登记经字段与完整广告校验后提交实时目录，冻结声明变化拒绝；没有插件反向 Probe。
内部 WorkerProbe 保留，用于节点管理，其通信期限由代码维护。
目录平铺不合并构建角色：每个域按实际需要拥有 values、状态和 transport 目标；application 装配所有端口。

公共执行/身份/编码合同来自 contracts，纯正文与读取权来自 infra/payload、infra/storage，
公共线上合同来自 contracts/protocol，共同通信来自 transport；本目录不再保留 common/Protocol。
完整发布、执行选择和实例广告按各自值合同比较；任务权限按 taskId 查询绑定记录，操作名称及输入/输出编码共同组成操作值。
请求中的省略发布字段、回执与选择之间的匹配仍遵循各自规则，不替换为完整值相等。
PluginCatalog 的同 UUID 重登记只比较冻结登记信息，心跳期限与在途计数独立维护。
租约已过期但尚未清扫的同 UUID 重登记先复核在线发布和端点冲突；拒绝时不续租，也不替换新端点持有者。
无冲突恢复只延长原记录租约，保留路由及未排空的在途容量。
目录更新先准备受影响发布桶、实例节点和返回事件，再提交；拒绝旧 UUID 不会撤销同端点的新实例。
执行事实收敛使用四个工作线程、最多八项排队及同插件实例去重，同一实例的阻塞查询只占一个工作线程。
轮询先取得 Drained 时，保留上游接管事实直到插件主动报告取得确认，避免迟到报告因记录已删除而无法排空。
控制通道按 endpoint+UUID 复用和淘汰，在途持有者保留自己的通道；节点和插件共用公共执行控制 RPC，
接收方由 endpoint 与准确实例身份确定；未知查询不推导退出。
NodeExecutionClient 的发布通道在缓存查找和锁外初始化后的安装阶段均复核实时节点目录；
已退役代次只由本次调用临时持有，不会在清理通知后重新进入缓存，旧失败不能删除新代通道。
目录复核、通道准备或流绑定在实际发起 RPC 前抛出的异常统一返回 Internal/NotStarted；
从调用 Channel::CallMethod 起，未知异常保留 MayContinue，不因本地异常推导远端未执行。
OpenStream 异常恢复时，诊断文本分配失败仍返回内部失败码及准确执行事实。
ExecutionControlClient 直接独占前置声明的 brpc::Channel，析构实现留在 `.cpp`，无需单字段 Impl。
NodeSession 拥有节点身份、容量、心跳与恢复；NodeControlClient 只拥有控制端地址和通信期限。
HTTP只映射协议、传递断连信号并持有收发资源；JobService::InvokeRoot完整拥有准备、接纳、等待、取消竞争及结果领取。NodeProjection 只依赖节点快照值，
内部目录规则不暴露给投影；RuntimeDb 仍负责现有受管 Schema 的非权威对账。

NodeDirectory 维护语义版本索引，根接纳冻结最高在线发布快照，整树共享。最高发布缺操作、容量不足或失效明确失败，不回退。
同一逻辑版本的所有在线实例保持相同发布版本文本；排序相等但文本不同的别名同时在线时拒绝。
全部注册操作共用根和子调用规则，同插件与跨插件调用均复用整树冻结的发布，无需依赖授权。

Platform 的内部节点/执行/TaskControl 协议各归所属业务。TaskControlRpc 在任务通信目标内直接适配
绑定确认、执行状态报告及子取消，授权和状态变更仍由 TaskCoordinator 维护。
task/TaskControlRpcBinding 绑定 ConfirmTaskBinding、共享 Workflow/Report 方法与控制 UUID，
插件侧绑定 ClaimExecution、共享 Workflow/Report 方法及 QueryTaskDelivery；公共客户端逐项核对固定服务、方法和消息类型。
HTTP 运维视图由 application 组合任务、载荷、结果及投影的独立只读快照，投递记录与真实执行退出分别观察。
静态身份采用 Schema 12，运维投影采用独立版本域的格式 15，投影默认路径为 data/platform_runtime_v15.db；投影不参与发布选择。

正式部署由独立看门狗监督 Platform 进程；自建进程保有 Process 对象，接管进程通过原生身份握手及 PID/tick 观察。
Platform 自行生成每代业务 UUID，同时把本进程 PID/start_ticks 写入元数据；每代唯一拥有 RuntimeDb/NodeProjection，三角色均
提交本机格式15投影；local 直接读取 PluginDirectory，cluster 读取控制端接受的节点报告，combined 同时包含两者。
全部角色启动完成后才在完整快照事务发布 ready=1。watchdog 只在启动阶段读取本机投影确认本次身份；
正常运行通过子进程 wait() 或同代观察监控退出，接管进程退出码未知时为 null；服务自身不发送 READY 管道消息。
Main 在初始化前装配 infra/process::ManagedProcess，受管模式取得实例锁、日志及管理端口，等待授权后解析配置快照。
正常启动与 --describe_config 共用 DescribePlatformOptions，实际运行描述和业务 UUID 由原生发布；看门狗异常重启可核验接管，
不更改 PID、业务 UUID 或在途任务。源配置变化仅作提示，需显式重启生效。
配置描述、校验与候选生成由 PlatformConfigCommand 使用既有 yaml-cpp 和 Platform 校验规则完成，
不启动业务服务或修改原文件。角色配置由部署事务在旧代真实退出后提交；插件绑定候选支持预期旧端点，
只迁移原来连接本机 RPC 的配置，包含卸载保留的实例配置，显式远端或独立运行的正文保持原样。

插件登记直接移动 PluginInstanceAdvertisement，经 PluginService/PluginDirectory 到 PluginCatalog。
Catalog 校验完整原声明后应用平台输入上限，并在同一同步边界维护幂等、冲突和退役信用；
NodeDirectory 在新的完整节点报告入口校验广告及报告关系，投影始终只消费事实。

执行角色完整绑定只在服务登记边界检查实际适配器，后续启动使用同一固定装配；不另存 controlBound 派生标记。
返回通知、结果确认和真实退出仍独立维护；未覆盖所有外部变化的有界复核等待继续保留。

待调度根任务保留在数量/字节有界的 JobExecutor；尝试预留暂满时保持 Pending，扫描继续尝试其他目标，容量事件合并唤醒。
根记录存活量受 Job/任务树额度约束；目录预留同时核对节点与准确插件实例的存活会话上限。
计算活动由每个插件的 max_running 本地门禁独立管理，Platform 不维护节点总活动上限或按插件活动计数。
活动暂满在插件本地排队，等待子调用的父任务让出本地额度、保留会话和输入，恢复业务前重新取得。
会话/记录硬满明确失败；父取消、父节点换代及期限唤醒后复核，结果返回不提前归还真实执行仍占用的额度。
子任务标识在任务安装前由已初始化的 UUID 生成器产生，正常运行不逐次读取系统熵。
生成器初始化、随机源回退及进程派生规则由 infra/identity 维护；准备记录和目录信用仍由原 RAII 归还，
深度及任务树约束保留原错误映射。

TaskPublication拥有出站正文流及准确节点通道，TaskControlRpc只拥有入站中转与协议适配。
ExecutionPublication统一本机与RPC的接纳、一次投递权和准确插件通道；NodeExecutionRpc仅处理入站通信。
两侧Publication均为实际执行交付和资源所有者，不能退化为仅转发调用的装配包装。
NodeSessionOptions/Ports位于NodeTypes，NodeControlClient不链接NodeSession实现。
