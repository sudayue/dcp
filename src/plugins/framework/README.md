# 插件公共框架

作者入口是 PluginExecutor、PluginExecutionContext 和 WorkflowContext；不暴露 RPC、数据库、账本或线程实现。
作者接口独立编译 WorkflowContext 的普通函数实现，具体执行器不需要链接执行运行库。

| 目录 | 职责 |
|---|---|
| application | PluginHostApp 协调启动/停止尝试，PluginHostGeneration 拥有加载器、数据/通信和整代收尾；PluginIdentityResolver 独立窄目标读取静态身份 |
| execution | PluginRuntime 统一授权、输入准备、分派、输出发布与最终结果；Compute/Workflow 维护不同运行机制 |
| registration | RegistrationSession 维护登记/续租/失租恢复，PluginRegistrationClient 适配通信 |

具体 Main 保留加载器与 inspect/verify/describe_config，公共配置混用政策和正式服务启动归 PluginProcessMain。
公共服务入口统一传输预算、日志/信号、退出保障和启动/停止顺序，不扫描或启动其他插件。

PluginRuntimeRpc 提供 Probe/Cancel/Query；PluginTaskSubscription 主动领取并建立反向流，先预留运行资源，
输入长度和摘要完整校验后才向本机节点领取一次执行权。结果沿同一流交付，ReportTaskResult 只确认有限元数据。
丢失确认查询原任务，不重执行。单个拥有线程串行领取/查询/报告，通信与待确认记录有界，满额停止领取。
领取响应丢失保留 fetch_id，并用 QueryTaskOffer 查询同一 offer；fetch_pending 表示原等待尚未结束，
此时不发起新领取，已连接输入的任务不重新交付。执行授权响应丢失只查询原 taskId、插件实例与节点，
仅 execution_authorized 且状态为 Authorized 才在原预算扣除总耗时后继续同一已准备任务，不重新授权或计算。
同一实例最多一个等待领取，空闲长轮询最多 30 秒，有活跃传输时最多 20 ms。
普通 ACK/closed 仅通知线程，不取消仍可能领取任务的 RPC；停止才取消领取与输入握手。
TaskStream 的 resultReady 保存实际编码终态元数据，完整 ACK 后冻结；ResultReceived 可恢复丢失确认，
Authorized 或通信关闭不证明完整接管，也不触发自动计算重放。

ComputeRuntime 保留有界队列、线程、期限通知和真实返回尾部；WorkflowRuntime 保留工作流栈和调用窗口，
等待归还 RuntimeActivity，恢复前重新获取。RuntimeAdmission 维护共享会话和输入，ExecutionTracker
分别记录取消、最终结果、Returned 与 Drained。超时和完成通知不证明实际资源已经退出。
PluginRuntime 请求和 ComputeRuntime 调用各自使用 RuntimeDrain 租约等待真实尾部；成员逆序释放保证
完成捕获、输入及执行退出报告先结束，最后归还排空租约。该租约不代替准入、活动信用或执行状态账本。

Compute/Workflow 只提供候选字节，PluginRuntime 从操作定义建立输出编码、核对预算与实际回执并提交唯一终态，
再交付同一结果。发布期间取消与最终提交在账本同步边界内竞争，迟到成功不覆盖取消。
两种机制及统一入口共用候选结果规则：成功字节受调用预算限制，诊断超额释放，消息保留至多4KiB。
机制注入入口核对共享准入、活动和停止对象及实际容量；统一入口只接纳完整任务绑定。
作者进度与执行账本复用非空、128字节阶段名的同一值规则，版本仍由账本生成。
WorkflowRuntime 协调子输入交付、来源保活、取消复核与结果获取；codec、准备及消费仍在父工作流活动期间。
零字节子调用同样持有父退出租约，完成通知之后的通信捕获仍参与排空。

PluginHostApp 串行协调每次启动/停止尝试，PluginHostGeneration 完整拥有装配和收尾资源。
先关闭准入并请求取消，排空执行/数据/通信借用后逆序释放。
失败保留整代、拒绝重启，重复停止不延长首次期限；析构未排空时在组件析构之前失败退出。
状态、取消和真实退出能力保留到对应排空阶段结束，正式 Main 继续使用 HostProcessExitGuard。
共用 TaskStream 由 HostGeneration 直接关闭/排空，PluginRuntimeRpc 不管理该生命周期。
订阅、运行时、结果报告和通信收尾继续使用首次停止的同一个绝对期限，后续 Stop 不刷新预算。
退出账本分别维护本机 Drained 与上游接管确认；确认失败保留事实并重试，未确认事实占满容量时拒绝新准入。
运行时确认报告排空后，整代所有者才关闭报告通道；确认不等待控制端整树回收。

LoadedPlugin 支持 Compute、Workflow 和混合实例。登记使用冻结身份/能力描述，恢复不重放业务计算。
WorkflowContext::ForPlugin(PluginId) 返回借用 PluginCaller，Call(operation, rawParams) 支持单次、集合和惰性窗口。
业务自己编解码，输入所有权、结果索引、窗口额度及失败策略保持；句柄不得跨线程或越过工作流返回。
上下文提供 Runtime 赋予的 taskId/rootTaskId，只用于业务溯源；算法输入不包含任务授权身份。
惰性消费使用 CallItemSummary 保存回执或失败，不保留已消费的字节。
CallBatch 维护提交/完成、结果槽位与真实字节预算；异步回复只持有独立回复状态。
取消闭包由父会话独占，避免“取消闭包→客户端Call→回复回调→集合”的拥有环；消费及捕获释放在锁外。
上下文不能跨线程共享，不得持有业务锁跨 Call，也不得依赖等待期间保持 OS 线程局部状态。

公共值合同来自 contracts；PluginRuntime 根据冻结操作建立输出编码并提供实际实例回执。
RPC 编码失败作为传输事实报告，不改变已提交的业务结果。TaskInvocationClient 共享子调用与退出报告账本，
停止先 CloseInvocations，保留报告通道直到执行尾部退出，再 Close 全部通信并确认排空。

PluginTaskRpcBinding 只依赖公共任务合同，绑定本机节点服务与节点 UUID。共同通信账本归 transport，
本地正文载荷及文件缓存归 infra/payload、infra/storage；插件不包含/链接 Platform 内部协议或 RPC 支持。
Probe 通过只读订阅快照报告 subscription_transfers、pending_result_confirmations、fetching_task；
outbound_rpc_tails 包含子调用和订阅 RPC。观测不修改任务、调度或退出事实。
