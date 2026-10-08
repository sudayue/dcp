# 通用插件运行框架

本目录提供内部 PluginExecutor、PluginRuntime、注册/RPC、身份解析与 PluginHostApp。
具体进程为src/plugins/Builtin/acoustic和src/plugins/External/Model；旧acoustic_tl及客户端SDK已移除。

混合宿主共用ExecutionTracker维护逻辑结果、业务返回和资源排空三项独立事实。
退出租约最后析构，覆盖输入、预算、完成捕获及准入尾部；取消仅请求结束并可先交付逻辑结果。
退出按准确scope向本机节点报告，失败仍可查询，重复取消不覆盖既有终态。
通用 `dcp_data_core/runtime/rpc` 与Platform共用，宿主不链接Platform实现。
超过64KiB的输入/结果发布为生产者托管DataRef，按真实长度计费；执行前直取并核对SHA-256，
执行器只接收拥有inline数据。每份真实输入副本分别预留；临时目录按进程UUID隔离。

~~~text
PluginExecutor.h       同步 Execute 与 PluginExecutionContext
Runtime/               有界队列、真实执行槽、完成权、注册维护与停止
Rpc/                   v4 混合 Probe/Execute、注册与本机执行确认；协议转换和请求所有权
Identity/              schema 6 静态发布只读解析
App/                   已加载实现的生命周期组合、实例配置和失败回滚
~~~

Execute 借用本次输入和上下文，返回拥有载荷的 ExecutionOutcome，不保留参数引用。
Descriptor 由装配层确定；实例 UUID 每次启动重新生成。
Runtime 同时限制运行/排队条数和输入字节，回调在锁外且只交付一次。
超时只结束等待，算法与已接管完成权的回调尾部都退出后才释放真实槽、请求和动态库。期限/停止通知由两个可回收通知线程处理，Monitor 不调用外部回调；通知积压仍占运行/排队名额及排队输入字节。两个通知线程都阻塞时通知可排队，Monitor 仍推进期限与故障停止；WaitStopped 按配置期限返回排空结果，不在阻塞回调中等待自身。

PluginHostApp 在当前具体进程中启动监听/Runtime/登记，不拉起其他进程。
外部动态库 ABI 封装在 External/Model，不进入通用框架；当前没有可安装的通用 Plugin SDK。

## 工作流运行时迁移

新增 WorkflowContext 与独立 PluginWorkflowExecutor，插件作者在普通函数中使用
`context.Call(operation, input)`，不维护 Await/state；OperationRef 的 codec 留在业务适配层。
`Call(vector<ExecutionInvocation>, CallOptions)` 是集合重载，与单次 Call 共用一个调用端口。
类型化 `Call(operation, vector<Input>, options)` 同样复用该端口；编解码留在父 activity，
不会在 RPC 完成线程执行业务 codec，解码失败的 StopPending 会阻止后续新派发。
CallOptions.maxInFlight 限制窗口，failurePolicy 支持 CollectAll/StopPending，结果保持输入顺序。
`Call(operation, workItems, prepareInput, consumeResult, options)` 按当前窗口惰性准备，
每项编码后预留真实输入字节，再准备下一项；准备、解码和消费均在父 activity 内串行执行。
窗口覆盖准备开始到消费完成，下一窗口在当前窗口消费结束后开始。消费得到类型化拥有结果
及平台验证的实际回执，可返回业务校验失败。摘要区分成功回执、失败及未派发，保留原索引。
该重载默认 StopPending；准备、解码、消费首错均阻止新准备/派发并请求取消在途项。
异步回调仅捕获拥有型运行状态，不借用工作项、操作codec或用户栈闭包。

WorkflowRuntime 在 bthread 上保留普通 C++ 栈。它与 Compute PluginRuntime 共用 RuntimeActivity；
子调用等待归还 activity，普通恢复重新取得。会话、输入字节、等待和恢复排队分别计数。
同步 Compute 仍持有 activity 到真实执行和完成尾部结束。停止/期限由受控等待边界的内部
终止信号展开父栈，业务不得捕获并吞掉该信号。独立的单容量清理通道使非协作 Compute
仍占正常 activity 时也能展开父工作流；运行算法和借用资源仍须真正退出后释放。

工作流上下文不能跨线程共享，不能持有业务锁跨 Call，也不能依赖 OS 线程局部变量跨等待。
异步调用端口拥有输入和完成责任，可内联完成；取消仅请求结束，不保证远端算法已退出。
回调只保存结果和唤醒，不取得 activity 或继续执行业务。正式宿主在登记前注入拥有型
SubtaskClient：Call 只调用本机 Platform，平台验证后协调/代理，内部调用不创建 HTTP 子 Job。
HTTP v3 的三种独立进程拓扑已验证汇总及真实实例回执，验证详情见 docs/verification.md。

maxRetainedInputBytes 是混合实例内 Compute/Workflow 根请求与集合输入的共同预算；
maxCallInputBytes 是一个集合当前持有输入的上限，不能替代总额预留。完整列表预留在调用前
一次取得；惰性窗口逐项取得，失败回滚当前窗口，额度保持到该窗口及完成回调捕获均释放。
结果消费取走业务字节后归还相应保留额度，不把已消费字节继续计入之后的窗口。
父停止后仍持有非空子输入预留时 WaitStopped 返回未排空；不能把父会话退出当作输入已释放。
正式宿主通过一份 RuntimeAdmission 统一逻辑会话和输入准入，并独立排空 SubtaskClient 的真实
RPC 尾部（包含零字节及内联回调后的发起尾部）。Runtime 的 Lease 最后释放；Compute 的
RunCleanup 另行证明自己的预算/输入析构尾部已退出，不能以共享账中的其他 Workflow 推断它的排空。

LoadedPlugin 可以交付 executor、workflow 或两者；每个已启用操作必须有相应处理器。
Probe携带完整发布与启用子集、共用activity、会话/输入账本、waiting/resumeQueued、
RPC尾部及数据借用。停止中仍可只读Probe，注册/路由消费者拒绝stopping实例。
unknown_execution_exits表示逻辑结果已交付而业务返回未确认；Returned与Drained分开计数。
这些账本分别采样，不是跨账本事务或整体排空证明，停止仍须实际等待各依赖尾部。
具体程序可指定每个操作的资源合同，宿主与实例覆盖取更小值，登记实际输入/结果能力；
完整发布仍保留原定义。WorkflowContext::MaxResultBytes给出本次已接纳结果上限，业务在分配前估计，
宿主继续在返回边界复核实际长度。
Workflow 宿主必须配置本机 platform_endpoint。插件执行先确认本机已登记的控制绑定并领取 scope
一次执行权；同 scope 重送失败，request_id 仅关联。确认只发合同和长度，返回当前剩余期限。
