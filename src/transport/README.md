# transport — 共同执行通信

TaskExecution 是不依赖 brpc/protobuf 的任务交付接口，TaskRequest 拥有输入 Payload，TaskOutcome 拥有结果或失败。
它通过独立目标 dcp_task_runtime 供计算运行时和 JobRegistry 使用，不将本地文件句柄引入 contracts。
TaskStream 实现有界输入推送、结果回传和完整接收确认，TaskRelay 按块双向中转并传播背压。
根任务通过 PublishTask 发布，插件通过 FetchTask/FetchTaskStream 主动领取和连接输入。
子调用使用 InvokeChildStream，父节点/控制端逐块中转；公共及内部服务统一使用 RPC v9。
正式宿主和父结果槽保有完整输入/结果；旧引用协议及主动插件 Execute 网络链已移除。

子调用握手只携带输入合同、真实长度、预算及父来源。控制端先准备任务并冻结输出合同和实际插件身份，
调用方与中转在握手确认后才开放正文。已绑定的执行握手仍要求完整输出选择；流正文不能改变选择。
TaskCoordinator 的准备记录拥有节点预留及通信尾部，尚未转发就释放时关闭任务并归还信用，转发权只能领取一次。
同进程父节点直接复用准备逻辑，远程父节点使用拥有型握手客户端；两者都只逐块中转正文。
客户端账本统一持有流和元数据 RPC 的取消端口；流回调和握手实际结束前不归还许可。
单次取消同时关闭流并取消仍在途的握手 CallId，不借用 Controller，也不宣称远端算法已退出。

TaskStream 的 ClientCall、ServerCall 分别维护本端阶段和完成权。无正文阶段用各自 Stage 枚举表达；
AcceptSource/CreateReceiver 把输入/结果角色与 brpc 建流方向分开，AcceptConsumer 支持订阅方反向连接中转。
待发送输入由 Payload 分支拥有，接收阶段由 Receiving 分支共同拥有接收器和容量许可。
同一 variant 只激活一个分支，避免用阶段枚举与多个独立 optional 拼出不合法组合。
会话登记表保留回调对象到 on_closed，不使用成员自保活。发送工作项拥有发送正文；发送结束即可释放正文，
交付确认仅保留状态。Close 发起关闭，WaitDrained 等待登记会话、发送工作项及回调尾部排空；
通信排空不能证明远端算法已经退出。准入、接收工厂和业务完成回调均在内部锁外执行。

流握手 RPC 独立登记 CallId，关闭时取消，并在 Controller、消息和完成捕获销毁后移除。
拒绝握手同样接受并保留流身份，等待调用方处理拒绝后关闭，期限兜底回收；提前关闭会使 brpc
将具体拒绝覆盖为 EREQUEST。TaskReport 仅报告交付事实，正文仍由最终消费者的 TaskOutcome 拥有。
中转只有两端握手成功后才允许正文；完成通知保留捕获到两端实际关闭，并计入 WaitDrained。

ExecutionCodec 负责 contracts 普通值与公共 RPC v9 线上合同之间的字段转换、限额和边界校验。
正文在 64 KiB 以内使用内存，更大正文用文件完整接收，单块上限 1 MiB；所有根/子调用共用绑定流。
成功发送只编码已经提交的完整结果，编码错误作为传输失败报告，不补齐回执或改写业务终态。

TaskInvocationClient 拥有 Channel、请求、Controller、响应、一次完成权及通信尾部；不选择节点/控制角色。
TaskRpcBinding 绑定流子调用、授权、状态报告及取消方法，构造验证方法名、请求/响应类型及同一服务约束。
公共插件绑定显式提供可选 QueryTaskDelivery 描述符，内部控制绑定省略它，不通过服务名推测角色。
发布确认丢失在原期限内仅查询原 taskId 和节点实例，未知不推导退出；不重新发布计算。
Source 与 Relay 在锁外应用装配的失败政策；本地子发布在正文开放前冻结一次政策，合法 ACK 与政策结果分别维护。
AuthorizeExecution 响应丢失时查询原任务、插件和节点；仅 execution_authorized 且状态为 Authorized
可继续同一已准备任务，授权及查询耗时从原预算扣除，不重发授权或新建计算。
descriptor 来自进程生命周期稳定的生成协议；客户端固定发送方 UUID，每次调用显式提供绑定的接收方 UUID。

插件的 PluginTaskRpcBinding 使用公共 TaskInvocationService 和节点 UUID；Platform 的 TaskControlRpcBinding
使用内部 TaskControlService 和控制 UUID。公共实现不包含平台内部协议或角色专用实现。
FetchTask 的稳定 fetch_id 关联原领取；响应丢失后 QueryTaskOffer 只查询这一关联，原等待仍在时继续查询，
已经连接输入的任务不再次交付。
所有请求共用一个账本，包括零字节调用及同步报告/取消。CloseInvocations 关闭业务发起并取消在途业务，
保留退出控制通道；最终报告结束后 Close 全部通信并 WaitDrained。通知结束不证明远端算法退出。

公共 Proto 在 contracts/protocol，Platform 内部 Proto 在所属业务的 protocol 子目录，全部使用 DcpProto.cmake。
ExecutionControlClient、ExecutionTransportFailure、TaskInvocationRpcSupport 分别归 Platform 执行/任务通信。
本模块不维护调度、登记恢复、授权或业务终态，不链接 Platform、插件宿主或声学实现。

完整接管确认丢失时查询原任务的 ResultReceived/Reported 事实，只重确认有限结果元数据，不重放算法。
通信关闭不能证明真实执行退出，resultConfirmed/closed 回调各自报告接管及通信尾部事实。
resultReady 在执行端编码终态帧前观察实际有限元数据，包含正文前准入拒绝和期限失败；
完整 ACK 前的发送失败可以替代待发报告，ACK 后固定确认内容，始终不持有第二份结果正文。
ObserveDelivery 在握手阶段追加中转观察者，分别隔离异常；完成权只有一次，捕获保持到两个 on_closed 的真实尾部结束。
