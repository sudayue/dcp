# 通用插件运行框架

本目录提供内部 PluginExecutor、PluginRuntime、注册/RPC、身份解析与 PluginHostApp。
具体进程为 src/plugins/Builtin/acoustic_tl 和 src/plugins/External/Model。

~~~text
PluginExecutor.h       同步 Execute 与 PluginExecutionContext
Runtime/               有界队列、真实执行槽、完成权、注册维护与停止
Rpc/                   v4 Compute Probe/Execute 与注册客户端；协议转换和请求所有权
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
CallOptions.maxInFlight 限制窗口，failurePolicy 支持 CollectAll/StopPending，结果保持输入顺序。
当前只实现拥有完整输入列表的工具，惰性准备和串行消费接口尚未接入。

WorkflowRuntime 在 bthread 上保留普通 C++ 栈。它与 Compute PluginRuntime 共用 RuntimeActivity；
子调用等待归还 activity，普通恢复重新取得。会话、输入字节、等待和恢复排队分别计数。
同步 Compute 仍持有 activity 到真实执行和完成尾部结束。停止/期限由受控等待边界的内部
终止信号展开父栈，业务不得捕获并吞掉该信号。独立的单容量清理通道使非协作 Compute
仍占正常 activity 时也能展开父工作流；运行算法和借用资源仍须真正退出后释放。

工作流上下文不能跨线程共享，不能持有业务锁跨 Call，也不能依赖 OS 线程局部变量跨等待。
异步调用端口拥有输入和完成责任，可内联完成；取消仅请求结束，不保证远端算法已退出。
回调只保存结果和唤醒，不取得 activity 或继续执行业务。正式宿主和 RPC 子调用尚未接线，
目前验证覆盖嵌套调用、窗口、停止/期限、容量、类型化 codec 和回调尾部。

maxRetainedInputBytes 是 WorkflowRuntime 内所有根请求与集合输入的共同预算；
maxCallInputBytes 仅是一个集合的输入上限，不能替代总额预留。集合预留在调用前一次取得，
不足时返回容量失败且不派发子调用；额度保守保持到整个集合及完成回调捕获均释放。
父停止后仍持有非空子输入预留时 WaitStopped 返回未排空；不能把父会话退出当作输入已释放。
正式宿主尚须把 Compute 与 Workflow 的总准入统一，并独立排空 SubtaskClient 的真实 RPC 尾部。
