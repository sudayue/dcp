# transport — 共同执行通信

ExecutionV7Codec 负责 contracts 普通值与公共 RPC v7 线上合同之间的字段转换、限额和边界校验。
成功发送只编码已经提交的完整结果，编码错误作为传输失败报告，不补齐回执或改写业务终态。

TaskInvocationClient 拥有 Channel、请求、Controller、响应、一次完成权及通信尾部；不选择节点/控制角色。
TaskRpcBinding 只绑定四种固定任务方法，构造验证方法名、请求/响应类型及同一服务约束。
descriptor 来自进程生命周期稳定的生成协议；客户端固定发送方 UUID，每次调用显式提供绑定的接收方 UUID。

插件的 PluginTaskRpcBinding 使用公共 TaskInvocationService 和节点 UUID；Platform 的 TaskControlRpcBinding
使用内部 TaskControlService 和控制 UUID。公共实现不包含平台内部协议或角色专用实现。
所有请求共用一个账本，包括零字节调用及同步报告/取消。CloseInvocations 关闭业务发起并取消在途业务，
保留退出控制通道；最终报告结束后 Close 全部通信并 WaitDrained。通知结束不证明远端算法退出。

公共 Proto 在 contracts/protocol，Platform 内部 Proto 在所属业务的 protocol 子目录，全部使用 DcpProto.cmake。
ExecutionControlClient、ExecutionTransportFailure、TaskInvocationRpcSupport 分别归 Platform 执行/任务通信。
本模块不维护调度、登记恢复、授权或业务终态，不链接 Platform、插件宿主或声学实现。
