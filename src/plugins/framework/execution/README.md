# 插件执行管理

PluginRuntime 是唯一业务入口和最终结果提交者。ComputeRuntime 管理有界计算队列与真实线程尾部，
WorkflowRuntime 管理工作流会话、等待和恢复；两者共享 admission/activity/tracker。
正式子调用由 TaskInvocationClient 和共用 TaskStream 交付本地结果，PluginTaskDelivery 接收直接指派任务并建立接收端。
PluginRuntimeRpc 注册任务接收、取消及真实执行状态查询服务。

PluginRuntime 只通过 Compute/Workflow 机制及共享账本装配，通过 PrepareTask/Task::Execute 接管任务，
完成统一交付 TaskOutcome。Workflow 子调用只使用 invokeTask，测试也通过同一接收工厂预留结果槽位。
ExecutionTracker 只维护任务记录，退出租约由请求及真实尾部直接共享持有，不另建租约查询索引。
租约保存 taskId 和报告所需 nodeInstanceId；根身份由执行绑定和作者上下文维护。

Compute 的内部任务记录现在拥有协议无关 TaskRequest，输入可以是内存或本地文件。
内存入口转为同一任务记录；CalculateTaskAsync 接纳已完整接收的本地载荷。
排队按真实字节计费，取得执行槽后读取文件，并为算法内存副本单独预留额度。
排队超时不读取输入、不调用算法；运行取消通知不释放仍在使用的文件及实际槽。
Workflow 根会话同样拥有 TaskRequest，文件只在取得父 activity 后读取，为真实内存副本另行预留。
PluginTaskDelivery 在建流 RPC 边界解析唯一输入头；PluginRuntime.PrepareTask 使用该长度核对实例、冻结合同和固定操作容量，保留任务名额和输入额度；
流按已解析长度完整接收后才取得一次执行授权，并将同一份预留交给执行机制，未提交记录释放时报告 NotDispatched/Drained。
preparedSessionLease 同时拥有会话名额和输入额度；执行机制接管该租约，不额外申请零字节会话或重复计费。
独立机制消费者未提供预留时，按真实输入长度申请会话；文件读取的额外内存副本仍单独计费。
正式任务通过节点 PublishTask 和插件 ExecuteTask 正向交付完整输入和结果，子调用通过 InvokeChildStream 回传。
输入完整后才申请一次执行权；授权响应丢失查询原 task，核实 Authorized 后继续同一准备好的任务并扣除总耗时。
结果 ACK 和元数据确认恢复由 PluginTaskDelivery 的有界记录维护，不重新派发或计算。
宿主先停止新任务接纳，再取消并排空运行时、流及结果确认尾部，最后结束报告与子调用通道的使用期。

逻辑结果、业务返回与 Drained 是独立事实；回调锁外交付且只交付一次。
执行、输入、完成捕获和来源借用均结束后才归还相应资源；额度与停止信号由实例共享。

统一入口与 Compute 各自持有独立的 RuntimeDrain；请求对象以 RAII 租约保活对应的真实尾部。
租约声明在输入、完成捕获和执行退出租约之前，最后析构；最终退出报告返回后才能确认排空。
等待沿用首次停止的绝对期限，不将准入额度、业务终态或已发送完成通知当作尾部退出。
RequestStop 只关闭接纳并请求结束；WaitStopped 的成功才确认所属尾部已排空，void Stop 只是有界请求并等待。
Compute 的等待包含其算法、完成捕获和线程；统一入口还等待请求尾部和退出事实被上游接管。
宿主仍须独立排空流、子调用通信和作者后台资源；不能在算法或完成通知内等待自身。

Compute/Workflow 从静态 enabledOperations 配置取得当前操作的固定结果上限，PluginExecutionBudget 只维护期限、绑定和生命周期。
子调用不携带结果接收预算；远端按自身固定操作上限返回，中间结果不受父最终结果上限限制。
工作流结果槽在就绪时拥有 TaskOutcome，普通集合在父 activity 消费后保留完整 ExecutionOutcome，
直至集合结果交还调用者。惰性窗口在同一派发和等待循环内逐项消费，消费者返回后先销毁剩余正文，
再释放接收和内存额度，仅保存原真实回执或失败摘要；只读消费、移动和消费异常遵循同一释放顺序。
无正文阶段用 Stage 枚举表示，不使用阶段与多个 optional 拼接结果状态。
接收头到达时先预留集合结果真实长度；大结果成为本地文件，取得父 activity 后先记入内存副本额度再读取。
业务 codec 在父 activity 执行，完成线程不解码；结果槽、取消闭包与实际通信捕获分别持有必要资源。
宿主流池覆盖入站逻辑任务及它们的子调用窗口，发送字节和本地文件存储只有一份账本。
调用者获得结果早于远端真实尾部结束时，下一次子调用在正文准入前等待同树已返回任务交还信用，
受原期限与父取消约束。运行中容量不足仍拒绝，不增加执行节点积压队列，不重试执行。

最终进程配置由 App 接纳；HostGeneration 在资源创建前形成并接纳完整广告。
Runtime 不重新扫描冻结广告或内部 UUID，只校对共享机制、实例及每操作实际结果上限相等。
Compute Finish、Workflow Run 各自规范化一次作者候选；上层根据冻结合同建立成功值，正文所有权转换直接移动字段。
实际文件读取、内存副本、接收长度和停止竞争继续在资源使用位置维护。
作者上下文负责进度、窗口和失败策略的输入规则，内部账本维护状态与版本；阻塞后的取消和容量复核保留。
Workflow 的 InputReservation 从零额度建立，只有 Extend 成功才增加已持有字节；普通集合、惰性窗口和文件副本
沿用同一预留方式，零字节出站捕获仍持有父退出租约。
既有任务引用通过精确查找和实例关联处理；非空未知含畸形 taskId 返回未知，非空错误目标含畸形实例返回 InstanceMismatch；缺请求或必填字段仍按入口错误处理，
不会证明真实退出或授予重新执行权。
