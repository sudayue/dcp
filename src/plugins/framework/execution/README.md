# 插件执行管理

PluginRuntime 是唯一业务入口和最终结果提交者。ComputeRuntime 管理有界计算队列与真实线程尾部，
WorkflowRuntime 管理工作流会话、等待和恢复；两者共享 admission/activity/tracker。
正式子调用由 TaskInvocationClient 和共用 TaskStream 交付本地结果，PluginRuntimeRpc 管理同一流池的接收端。

Compute 的内部任务记录现在拥有协议无关 TaskRequest，输入可以是内存或本地文件。
内存入口转为同一任务记录；CalculateTaskAsync 接纳已完整接收的本地载荷。
排队按真实字节计费，取得执行槽后读取文件，并为算法内存副本单独预留额度。
排队超时不读取输入、不调用算法；运行取消通知不释放仍在使用的文件及实际槽。
Workflow 根会话同样拥有 TaskRequest，文件只在取得父 activity 后读取，为真实内存副本另行预留。
PluginRuntime.PrepareTask 在接收正文前核对实例、冻结合同及本机授权，保留任务名额和输入额度；
完整接收后将同一份预留交给执行机制，未提交记录释放时报告 NotDispatched/Drained。
ExecuteTask 直接交付本地结果，正式根任务通过 ExecuteStream，子调用通过 InvokeChildStream 回传。内联入口仅接受有界完整字节。
PluginRuntimeRpc 关闭并排空流握手、拒绝流及传输尾部后，宿主才能结束运行时与报告通道的使用期。

逻辑结果、业务返回与 Drained 是独立事实；回调锁外交付且只交付一次。
执行、输入、完成捕获和来源借用均结束后才归还相应资源；额度与停止信号由实例共享。

统一入口与 Compute 各自持有独立的 RuntimeDrain；请求对象以 RAII 租约保活对应的真实尾部。
租约声明在输入、完成捕获和执行退出租约之前，最后析构；最终退出报告返回后才能确认排空。
等待沿用首次停止的绝对期限，不将准入额度、业务终态或已发送完成通知当作尾部退出。

工作流结果槽在就绪时拥有 TaskOutcome，在父 activity 消费后保存 ExecutionOutcome。
无正文阶段用 Stage 枚举表示，不使用阶段与多个 optional 拼接结果状态。
接收头到达时先预留集合结果真实长度；大结果成为本地文件，取得父 activity 后先记入内存副本额度再读取。
业务 codec 在父 activity 执行，完成线程不解码；结果槽、取消闭包与实际通信捕获分别持有必要资源。
宿主流池覆盖入站逻辑任务及它们的子调用窗口，发送字节和本地文件存储只有一份账本。
调用者获得结果早于远端真实尾部结束时，下一次子调用在正文准入前等待同树已返回任务交还信用，
受原期限与父取消约束。运行中容量不足仍拒绝，不增加执行节点积压队列，不重试执行。
