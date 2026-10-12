# transport — 共同执行通信

TaskExecution 是不依赖 brpc/protobuf 的任务交付接口，TaskRequest 拥有输入 Payload，TaskOutcome 拥有结果或失败。
它通过独立目标 dcp_task_runtime 供计算运行时和 JobRegistry 使用，不将本地文件句柄引入 contracts。
TaskStream 实现有界输入推送、结果回传和完整接收确认，TaskRelay 按块双向中转并传播背压。
生产根任务已接入 ExecuteStream。子调用的 InvokeChildStream、父节点/控制端中转和拥有型客户端已实现，
正式宿主和工作流结果槽已切换，本地控制与远程控制路径通过真实进程验证；所有公共及内部服务均使用 RPC v8；旧引用协议与数据服务已移除。

子调用握手只携带输入合同、真实长度、预算及父来源。控制端先准备任务并冻结输出合同和实际插件身份，
调用方与中转在握手确认后才开放正文。已绑定的执行握手仍要求完整输出选择；流正文不能改变选择。
TaskCoordinator 的准备记录拥有节点预留及通信尾部，尚未转发就释放时关闭任务并归还信用，转发权只能领取一次。
同进程父节点直接复用准备逻辑，远程父节点使用拥有型握手客户端；两者都只逐块中转正文。
客户端账本统一持有单次 RPC 或流的取消端口；流回调和握手实际结束前不归还许可。
单次取消同时关闭流并取消仍在途的握手 CallId，不借用 Controller，也不宣称远端算法已退出。

TaskStream 的 ClientCall、ServerCall 分别维护本端阶段和完成权。无正文阶段用各自 Stage 枚举表达；
待发送输入由 Payload 分支拥有，接收阶段由 Receiving 分支共同拥有接收器和容量许可。
同一 variant 只激活一个分支，避免用阶段枚举与多个独立 optional 拼出不合法组合。
会话登记表保留回调对象到 on_closed，不使用成员自保活。发送工作项拥有发送正文；发送结束即可释放正文，
交付确认仅保留状态。Close 发起关闭，WaitDrained 等待登记会话、发送工作项及回调尾部排空；
通信排空不能证明远端算法已经退出。准入、接收工厂和业务完成回调均在内部锁外执行。

流握手 RPC 独立登记 CallId，关闭时取消，并在 Controller、消息和完成捕获销毁后移除。
拒绝握手同样接受并保留流身份，等待调用方处理拒绝后关闭，期限兜底回收；提前关闭会使 brpc
将具体拒绝覆盖为 EREQUEST。TaskReport 仅报告交付事实，正文仍由最终消费者的 TaskOutcome 拥有。
中转只有两端握手成功后才允许正文；完成通知保留捕获到两端实际关闭，并计入 WaitDrained。

ExecutionCodec 负责 contracts 普通值与公共 RPC v8 线上合同之间的字段转换、限额和边界校验。
内联 RPC 上限为 64 KiB；大正文沿绑定流交付。成功发送只编码已经提交的完整结果，编码错误作为传输失败报告，不补齐回执或改写业务终态。

TaskInvocationClient 拥有 Channel、请求、Controller、响应、一次完成权及通信尾部；不选择节点/控制角色。
TaskRpcBinding 绑定内联/流子调用、授权、状态报告及取消方法，构造验证方法名、请求/响应类型及同一服务约束。
descriptor 来自进程生命周期稳定的生成协议；客户端固定发送方 UUID，每次调用显式提供绑定的接收方 UUID。

插件的 PluginTaskRpcBinding 使用公共 TaskInvocationService 和节点 UUID；Platform 的 TaskControlRpcBinding
使用内部 TaskControlService 和控制 UUID。公共实现不包含平台内部协议或角色专用实现。
所有请求共用一个账本，包括零字节调用及同步报告/取消。CloseInvocations 关闭业务发起并取消在途业务，
保留退出控制通道；最终报告结束后 Close 全部通信并 WaitDrained。通知结束不证明远端算法退出。

公共 Proto 在 contracts/protocol，Platform 内部 Proto 在所属业务的 protocol 子目录，全部使用 DcpProto.cmake。
ExecutionControlClient、ExecutionTransportFailure、TaskInvocationRpcSupport 分别归 Platform 执行/任务通信。
本模块不维护调度、登记恢复、授权或业务终态，不链接 Platform、插件宿主或声学实现。
