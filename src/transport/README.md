# transport — 共同执行通信

TaskExecution 是不依赖 brpc/protobuf 的任务交付接口，TaskRequest 拥有输入 Payload，TaskOutcome 拥有结果或失败。
它通过独立目标 dcp_task_runtime 供计算运行时和 JobRegistry 使用，不将本地文件句柄引入 contracts。
TaskStream 实现有界输入推送、结果回传和完整接收确认，TaskRelay 按块双向中转并传播背压。
来源统一由 TaskStream::Invoke 持有握手 RPC 并在确认后开放正文；需要控制握手时序的测试复用内部建流逻辑。
根任务通过 PublishTask 交给执行节点，再由执行节点调用插件 ExecuteTask 直接交付。
子调用使用 InvokeChildStream，父节点/控制端逐块中转；公共及内部服务统一使用 RPC。
正式宿主和父结果槽保有完整输入/结果；旧领取与反向正文连接已移除。

TaskStreamRequest 保存 requestId、本地输入长度缓存、接收上限、已选实例固定结果上限和本地绝对 deadline；
输入长度唯一来自建流 RPC request_attachment 的 TaskStreamFrame.input。缺失头与明确的零字节正文分别表达。TaskStreamChildRequest 组合传输请求、逻辑目标、父执行引用与控制端身份，
固定客户端身份由装配维护；子调用在同进程传递现有业务值，实际发送处一次编码，远端独立解码；TaskStreamContract 组合已选请求、完整 selection、输入/输出编码和准确 pluginInstanceId。
BoundExecution 组合 ExecutionAssignment、拥有型 Payload 和本地绝对 deadline；执行端口不重复传期限。
会话用 variant 保存待选择/已绑定合同，合同值不承载回调、同步或完成状态。
请求和合同用 C++20 默认完整值比较，`!=` 由语言重写；包括缺失长度与零长度的差异及精确 deadline。首次绑定兼容规则单独维护。

任务及子调用元数据不携带输入长度或按次结果预算。来源按拥有的 Payload 写一次输入头到建流 RPC 附件；
适配入口解析后缓存长度，接收器在正文前建立，中转 Bind 把同一长度转交下游附件，流内不重复发输入头。
控制端先准备任务并冻结输出合同和实际插件身份，
OpenChildStream 和 TaskRelay::Dispatch::open 返回 variant<TaskStreamContract, TaskReport>，
适配器安装成功合同后确认握手；没有外部 Context 回写。BindContract 核对原请求关联和输入头缓存，首次绑定接纳所选实例固定结果上限并只允许缩短期限；
已有绑定直接比较完整合同值，固定结果上限、发布、编码、实例和期限只接受精确匹配；正文开放后拒绝修改。
绑定确认、执行权领取及握手共用 TightenTaskDeadline 纯值规则：
以本跳请求发起时刻加远端剩余毫秒，与原绝对期限取较小值；本跳耗时已覆盖，不再次扣减。
远端超大时长先按原窗口比较，不能造成时钟溢出或延长原期限；调用完成后按当前时刻复核，不刷新执行窗口。
中转的 PublishTask/ExecuteTask 握手同样校验实际发出窗口内的非零剩余值，并在返回上游前安装收紧的合同。
BindHandshakeContract 只允许握手阶段收紧期限，身份、编码和容量沿用既有绑定约束；普通 BindContract 的精确重绑规则不变。
TaskCoordinator 的准备记录拥有节点预留及通信尾部，尚未转发就释放时关闭任务并归还信用，转发权只能领取一次。
同进程父节点直接复用准备逻辑，远程父节点使用拥有型握手客户端；两者都只逐块中转正文。
客户端账本统一持有流和元数据 RPC 的取消端口；流回调和握手实际结束前不归还许可。
单次取消同时关闭流并取消仍在途的握手 CallId，不借用 Controller，也不宣称远端算法已退出。

TaskStream 的 ClientCall、ServerCall 分别维护本端阶段和完成权。无正文阶段用各自 Stage 枚举表达；
来源 Create/Invoke 建流推送，插件 Accept 接收，中转 Bind 连接下游；不保留反向领取建流接口。
待发送输入由 Payload 分支拥有，接收阶段由 Receiving 分支共同拥有接收器和容量许可。接收器完成交付或回滚并销毁后，才归还接收名额。
同一 variant 只激活一个分支，避免用阶段枚举与多个独立 optional 拼出不合法组合。
发送工作项拥有发送正文；发送结束即可释放正文，交付确认仅保留状态。
内存正文以只读视图分块借给 IOBuf，外部拥有的缓冲与原生字符串共用该路径。
最后一个发送引用结束后才释放正文和拥有者，归还待发送字节额度；释放动作在流状态锁外执行。
各入口按值接收所属角色回调，必需回调缺失时拒绝建流：

| 角色回调组 | 必需回调 | 可选回调 |
|---|---|---|
| TaskStreamSourceCallbacks：发送输入并接管结果 | complete(TaskOutcome) | receiveResult、handshakeFailure、classifyFailure、resultReceived(TaskReport)、closed |
| TaskStreamExecutorCallbacks：接管输入并执行回传 | execute(TaskRequest, TaskDone) | admitInput、resultReady(TaskReport)、resultConfirmed、closed |
| TaskRelayCallbacks：双向中转 | complete(TaskReport) | classifyFailure、returned、resultReceived(TaskReport) |

完成权和通知权在锁内领取，失败政策在领取完成权后通过稳定快照于锁外执行；
裸 on_closed、Fail 和主动取消使用同一次领取，竞争失败者不执行退役等政策副作用。政策异常保留原失败。合法下游失败先校验阶段和原报告，再在同一锁内领取唯一政策与完成责任；分类后待 ACK，期间取消不重新分类。
回调及捕获析构在锁外执行；通知完成后不清空回调组。
角色回调由稳定共享快照持有，单端会话保留到真实 on_closed，活跃回调和发送工作项独立保留正在使用的快照。
中转保留到两端实际关闭及最后转发/回调尾部结束。握手期追加观察者和安装失败政策形成新快照，
正文开放后拒绝变更。外部继续持有已关闭 Session 也不会保留业务捕获。
快照、发送正文及借用资源先释放，再归还对应排空计数；WaitDrained 等待登记会话、握手、发送和回调尾部。
通信排空不能证明远端算法已经退出。

流握手 RPC 独立登记 CallId，关闭时取消，并在 Controller、消息、Channel、政策和角色快照销毁后移除。
handshakeFailure 属于 SourceCallbacks，由拥有型握手单独持有；发起者和完成闭包共同覆盖立即/异步回调尾部。
完成闭包复用 brpc::NewCallback，在函数返回后自动销毁；回调及异常收尾均在边界隔离异常，保证握手尾部归还。
输入接收器在握手前建立，失败通过握手回复保留原始错误码和诊断，不触发执行或结果确认记录。
拒绝握手同样接受并保留流身份，等待调用方处理拒绝后关闭，期限兜底回收；提前关闭会使 brpc
将具体拒绝覆盖为 EREQUEST。TaskReport 仅报告交付事实，正文仍由最终消费者的 TaskOutcome 拥有。
中转只有两端握手成功后才允许正文；完成通知保留捕获到两端实际关闭，并计入 WaitDrained。
主动 Close/Cancel 不等待沉默对端或原业务期限：下游立即关，已建立上游最多保留 50 毫秒停止事实发送尾部；
未握手或已拒绝的主动停止直接关两端，自然合成失败共用同一有限尾部。
通知尾部只由上游的 `result_received` 或首次绝对期限结束，迟到输入和下游事件不抢关，也不产生完整接管事实。
确认尾部从本端实际处理下游的 `on_closed` 起算，外部请求 Close 不等于关闭事件已经被处理。
同一 Endpoint 的接收与关闭回调由 brpc consumer 队列串行执行，失败政策尚未返回时不能假设该队列已建立确认尾部。
原报告一旦写出，不因随后关闭而再次分类；缺失 ACK 仅结束首次有限确认尾部，不再建立第二个通知窗口。
握手拒绝仍保留原错误回复至对端处理或原截止时间，不与主动关闭混成同一阶段。

ExecutionCodec 负责 contracts 普通值与公共 RPC 线上合同之间的字段转换和线上边界校验。
建流输入头及控制帧直接通过 butil 的 IOBufAsZeroCopyInputStream/IOBufAsZeroCopyOutputStream 与 protobuf
读写，不生成完整中间字符串；解析使用只读块视图，保留原 IOBuf 供中转，类型字节、元数据上限及字段校验仍生效。

TaskInvocationClient 的执行权领取响应丢失时只查询原任务，不重新领取或重执行业务。
CloseInvocations 关闭新调用和领取，保留投递查询、取消及退出报告，完整 Close 才关闭全部通信。
WriteTaskReport 只转换已确认报告的字段和枚举，不重复扫描回执；流在发送前精确校对冻结合同，
确认恢复复用该已确认快照，不为失败填充假成功合同。
持有冻结合同的流在发送成功前校验发布、编码和准确实例；接收边界独立核对同一冻结合同。
枚举编码显式映射并拒绝未知编码或阶段。
结果报告只解码长度、身份、编码与有限诊断，不重复决定结果容量；流头及节点权威记录按固定实例配置校验。
错误编解码共用失败码、执行事实和有界说明/诊断校验。成功报告与失败错误的 message 仅在超过 4096 字节时，
采用与 TaskStream 相同的 butil UTF-8 尾部截断策略；该策略可以额外移除截断边界的非法序列与 Unicode 非字符。
未超限（含正好 4096 字节）的说明原样保留；该调用不清洗消息内部，也不承诺超限尾部逐字节等价。
diagnostics 保持独立的 bytes 合同，仅按 64 KiB 上限截断，NUL 和其他字节不作文本转换。
三个读取结果使用明确 variant：
ReadTaskReport 返回 TaskReport 或本地拒绝诊断；合法远端失败仍是报告，可以被完整接管，本地协议拒绝不发送 ACK。
ReadExecutionStateResponse 返回状态、仅由 unknown=true 表达的 monostate 或错误诊断；上层查询可保留 optional。
ReadTaskDeliveryResponse 返回投递状态或失败报告，查询失败始终为 kMayContinue，不能成为未启动证明。
查询错误不授予执行权、不确认结果、不证明未启动或 Drained，确认记录按既有退避及停止期限收敛。
载荷接收按热/冷驻留意图选择内存或临时文件，不按固定字节阈值选择；单块上限 1 MiB。
所有根/子调用共用绑定流；控制端通过 Job 结果接收工厂在有限热工作集或独立冷缓存中完整接收。
超过单结果上限明确失败；冷容量等待、取消及停止由 Job 管理，四个流接收槽仍独立准入，不建立 HTTP 下载仓库。
成功发送只编码已经提交的完整结果，编码错误作为传输失败报告，不补齐回执或改写业务终态。

TaskInvocationClient 拥有 Channel、请求、Controller、响应、一次完成权及通信尾部；不选择节点/控制角色。
TaskRpcBinding 按角色选择 ConfirmTaskBinding 或 ClaimExecution，并绑定流子调用、状态报告及取消方法。
构造逐项验证固定服务、方法全名和请求/响应类型；不同职责的方法属于不同服务。
公共插件绑定显式提供可选 QueryTaskDelivery 描述符，内部控制绑定省略它，不通过服务名推测角色。
发布确认丢失在原期限内仅查询原 taskId 和节点实例，未知不推导退出；不重新发布计算。
Source 与 Relay 在锁外应用装配的失败政策；本地子发布在正文开放前冻结一次政策，合法 ACK 与政策结果分别维护。
Source 的原始握手错误回调只返回失败值，完成权领取后再执行已安装的实例政策。
Relay 的 RejectHandshake 返回本次领取并规范化的可选报告，适配器用它编码拒绝回复；完成观察者收到同一报告。
未领取时不重复分类或通知，适配器仍编码传入的合法失败，不能让空 RPC 响应把已知拒绝变成非法握手。
拒绝继续保留上游读取具体回复的尾部，下游立即关闭；分类或报告复制异常不免除已领取的完成及收尾责任。
ClaimExecution 响应丢失时查询原任务、插件和节点；仅线上状态 AUTHORIZED
允许继续同一已准备任务，领取及查询耗时从原期限扣除，不重发领取或新建计算。
descriptor 来自进程生命周期稳定的生成协议；客户端固定发送方 UUID，每次调用显式提供绑定的接收方 UUID。

插件的 PluginTaskRpcBinding 使用公共 PluginTaskService 的 ClaimExecution/QueryTaskDelivery、
WorkflowService 的 InvokeChildStream/CancelChild、ExecutionReportService 的 ReportExecutionState 和节点 UUID。
Platform 的 TaskControlRpcBinding 使用内部 TaskControlService 的 ConfirmTaskBinding、公共 Workflow/Report 方法和控制 UUID。
公共实现不包含平台内部协议或角色专用实现。
所有元数据 RPC 共用 RpcCall<Request, Response>，请求/响应/Controller 先析构，Permit 最后归还。
固定方法只在构造验证，运行中不再检查不可能为空的同一描述符。
所有请求共用一个账本，包括零字节调用及同步报告/取消。CloseInvocations 关闭业务发起并取消在途业务，
保留退出控制通道；最终报告结束后 Close 全部通信并 WaitDrained。通知结束不证明远端算法退出。
子调用的 Call 直接拥有业务 done 与一次完成权，SourceCallbacks.complete 只捕获 Call。
完成通知后保持 done；Permit 是先声明的成员，在业务捕获、通信阶段和同步资源析构后最后归还。
发起失败使用同一完成权交付，发起者、角色快照和拥有型握手分别覆盖其真实使用期。

公共 Proto 在 contracts/protocol，Platform 内部 Proto 在所属业务的 protocol 子目录，全部使用 DcpProto.cmake。
ExecutionControlClient、ExecutionTransportFailure 归 Platform 执行通信；绑定确认、状态报告及子取消的
控制侧协议适配直接由任务通信目标内的 TaskControlRpc 维护。
本模块不维护调度、登记恢复、授权或业务终态，不链接 Platform、插件宿主或声学实现。

完整接管确认丢失时查询原任务的 RESULT_RECEIVED/RESULT_CONFIRMED 事实，只重确认有限结果元数据，不重放算法。
resultReady 在执行端编码终态帧前观察有限元数据，包含正文前准入拒绝和期限失败；
观察成功不证明正文已发出，ACK 缺失也不证明调用方未接管。插件保留原报告及最多一份发送失败报告，
只在节点严格确认明确拒绝原候选后尝试另一份有限元数据；响应不确定时查询原任务，不重发正文或计算。
resultConfirmed 表示执行端收到完整接管 ACK；通信关闭和确认记录释放均不证明算法退出。
Source.resultReceived 表示完整接管合法正文或远端失败，本地合成通信失败不触发；
Relay.resultReceived 观察上游合法完整 ACK，returned 仅观察合法成功元数据，不证明完整接管。
完整结果接管和上游 ACK 校验同时提交一次完成权，外部观察回调可重入取消，但不能改写已接管的原报告。合法终态后，从本端实际处理下游 on_closed 起只保留最多 50 毫秒的 ACK 入口。缺失 ACK 不产生接管事实；已写出的合法失败保留原规范化报告，尚未完成的成功交付按确认超时收口，不按插件失联分类；重复取消不能延长尾部。执行端终态已写出后，主动取消不能再追加第二份失败终态。
closed 只表示本端真实流关闭，不能证明算法退出。各事件不持有第二份结果正文。
ObserveDelivery 在握手阶段追加中转观察者，分别隔离异常；完成权只有一次，捕获保持到两个 on_closed 的真实尾部结束。

登记/节点报告的 Codec 只公开完整实例广告读写：分配前检查条目数、线枚举、整数范围及实例身份/端点。
发布身份、版本、展示名、操作及启用操作名称在复制为业务字符串前按公共元数据长度上限拒绝超长输入；
实例名和 UUID 先校验，端点在解析前限制为 259 字节（253 字节 DNS 主机、冒号和 5 位端口），
超长前导零端口不作为规范线上地址接纳。
完整广告的领域规则由 Catalog 或 NodeDirectory 的接纳入口各执行一次；中间适配层移动同一广告，
不拆字段重建或重复 Validate。Catalog 先校验原声明，再单向收紧平台输入上限，不能用钳制掩盖非法能力。

子任务结果上限来自实际预留实例的固定操作配置，不按父任务或来源调用裁剪。
SelectedOperation 把固定 max_result_size 逐跳回传；来源、中转和执行端缓存同一上限。
控制与执行节点的子调用响应共用 ExecutionCodec::WriteSelectedOperation 转换同一冻结合同；
各 RPC 在会话握手确认后检查剩余期限并传入正毫秒数，codec 不重新采时或校验业务合同。
本地集合与文件资源继续按真实字节独立申请，不按固定结果上限预先分配内存。

ReadTaskReport 解码实际编码；持有冻结输出合同的消费者同时校对预期编码。
元数据确认 RPC 交由 NodeExecutionService 在锁下对当前权威记录校对编码、回执、实际长度与唯一确认，
不从同一报文取编码再作自比较。接收成功值改变正文所有权时不重新扫描相同元数据。

子流 SelectedOperation 的编码/身份/原请求关联、实际发出窗口及接收时有效性由
ExecutionCodec::ReadSelectedOperation 一次生成候选合同，直连来源和同步中转共用同一规则。
Session 在自己的阶段锁下再次核对仍可提交并冻结候选；普通合同重绑精确匹配不变。
该规则不创建执行权，也不把握手失败解释为未启动或真实退出。

TaskStream 按声明长度和接收工厂选择内存或文件正文。内存发送源把正文交给 brpc IOBuf 用户数据块，
最后一个库内引用退出后才释放；文件发送复用一个不超过 1 MiB 的读取缓冲。
接收直接同步借用 IOBuf backing_block 写入载荷，不复制整块暂存。
WaitDrained 同时等待正文 IOBuf 尾部，不能以 on_closed 代替内存源的真实退出。
TaskRelay 直接转发 brpc 拥有的 IOBuf，沿用 Stream 的有界背压；没有第二份 DCP 正文缓存，
并发、会话和实际待发送字节分别受现有限制。
