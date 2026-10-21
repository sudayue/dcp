# 插件执行管理

PluginRuntime 是唯一业务入口和最终结果提交者。ComputeRuntime 管理有界计算队列与真实线程尾部，
WorkflowRuntime 管理工作流会话、等待和恢复；两者共享 admission/activity/tracker。
正式子调用由 TaskInvocationClient 和共用 TaskStream 交付本地结果，PluginTaskDelivery 接收直接指派任务并建立接收端。
delivery 目录中的 PluginRuntimeRpc 注册任务接收、取消及真实执行状态查询服务。

PluginRuntime 共享拥有完整 Plugin，使用同一控制块取得 Compute/Workflow 行为接口并建立同实例唯一的 RuntimeAdmission、RuntimeActivity 和 ExecutionTracker，
向 Compute/Workflow 注入同一状态；宿主只提供冻结配置、停止信号及外部通信端口。通过 PrepareTask/Task::Execute 接管任务，
完成统一交付 TaskOutcome。Workflow 子调用只使用 invokeTask，测试也通过同一接收工厂预留结果槽位。
ExecutionTracker 只维护任务记录，退出租约由请求及真实尾部直接共享持有，不另建租约查询索引。
租约只保存 taskId 并保活账本；报告节点的 nodeInstanceId 只由 ExecutionTracker::Record 保存，
根身份由执行绑定和作者上下文维护。

Compute 与 Workflow 的内部任务记录拥有 PluginExecutionTask：关联 ID、完整 EnabledOperation 和本地输入。
CalculateAsync 接纳同一拥有型任务，输入可以是内存或本地文件；不再按名称从整张操作表补齐额度。
排队按真实字节计费，取得执行槽后读取文件，并为算法内存副本单独预留额度。
排队超时不读取输入、不调用算法；运行取消通知不释放仍在使用的文件及实际槽。
Workflow 文件输入只在取得父 activity 后读取，为真实内存副本另行预留。
PluginTaskDelivery 在建流 RPC 边界解析唯一输入头；PluginRuntime.PrepareTask 使用该长度核对实例、冻结合同和固定操作容量，保留任务名额和输入额度；
准备任务保留完整操作，Task::Contract 直接投影编码与固定 IO，Delivery 不回查配置。
准备不授予执行权；流按已解析长度完整接收后才取得一次执行授权，并将同一份预留交给执行机制，未提交记录释放时报告 NotDispatched/Drained。
preparedSessionLease 同时拥有会话名额和输入额度；执行机制接管该租约，不额外申请零字节会话或重复计费。
独立机制消费者同样显式装配 RuntimeAdmission，并提交完整有效任务；未提供预留时按真实输入长度申请会话。
共享会话与持有输入总额只由 RuntimeAdmission 接纳，Workflow 局部计数只负责统计与机制排空。
RuntimeActivity::Acquire 返回独占活动信用的可移动 Lease；空租约表示停止前未取得信用，Reset 幂等归还。
租约只共享保活内部计数状态，不反向拥有运行时；停止查询在活动锁外执行，获取不逐次分配堆对象。
Compute 将租约移入 Run 后才复核停止和期限，并在 IsDrained 后的 ReleaseRun 释放；算法返回不能提前归还。
Workflow 在等待前释放活动租约、恢复前重新取得，根终止通过独立 cleanup 租约展开栈，完成通知仍持有相应信用。
PrepareRequest 同步返回准备失败；真正 TaskDone 只在 Execute 安装，不经过临时回调或共享 optional。
Request 保存完整绑定、操作、期限及预留，不保留执行预算。完整输入交付后，DispatchInput 在授权前局部构造
PluginExecutionBudget；授权收紧的期限同时更新请求和预算，随后将预算移交实际机制。
准备拒绝仍对已有退出租约报告 Returned 并提交唯一终态，资源尾部析构后才 Drained；重复准备不修改原记录。
文件读取的额外内存副本仍单独计费，Activity、Compute 队列、集合窗口和结果额度保持独立。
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

Compute/Workflow 直接使用 PluginExecutionTask.operation 的固定输入/结果上限，机制不保留操作目录或全局 IO 回退。
PluginExecutionBudget 只维护期限、绑定和生命周期。
子调用不携带结果接收预算；远端按自身固定操作上限返回，中间结果不受父最终结果上限限制。
工作流结果槽在就绪时拥有 TaskOutcome，普通集合在父 activity 消费后保留完整 ExecutionOutcome，
直至集合结果交还调用者。惰性窗口在同一派发和等待循环内逐项消费，消费者返回后先销毁剩余正文，
再释放接收和内存额度，仅保存原真实回执或失败摘要；只读消费、移动和消费异常遵循同一释放顺序。
无正文阶段用 Stage 枚举表示，不使用阶段与多个 optional 拼接结果状态。
接收头到达时先预留集合结果真实长度；大结果成为本地文件，取得父 activity 后先记入内存副本额度再读取。
业务 codec 在父 activity 执行，完成线程不解码；结果槽、取消闭包与实际通信捕获分别持有必要资源。
子调用身份构造和通信派发共用逐项失败边界；字符串分配或派发异常仍按集合失败策略取消或等待已派发项，
恢复父 activity 并归还等待计数，完成通知保留已观察的可能继续事实，迟到回复只使用独立回复状态。
已初始化的 UUID 生成器不依赖每次调用读取系统熵；系统熵源在运行期不可用时仍可派发后续子调用。
宿主流池覆盖入站逻辑任务及它们的子调用窗口，发送字节和本地文件存储只有一份账本。
调用者获得结果早于远端真实尾部结束时，下一次子调用在正文准入前等待同树已返回任务交还信用，
受原期限与父取消约束。运行中容量不足仍拒绝，不增加执行节点积压队列，不重试执行。

最终部署标量由 App 接纳；PreparePluginInstance 在资源创建前一次派生有效实例配置。
只有实际启用操作决定机制、会话上限、子调用窗口及连接要求；HostStatus 和登记从该配置投影。
Runtime 建立同一状态并直接注入内部机制，不在自行装配后再用 SharesState/Supports 反推配置。
Compute/Workflow 是 execution 内部机制，独立消费者测试仍可验证各自算法；独立机制入口的队列、窗口、停止及副本检查
不定义另一套共享会话/输入总额政策。Runtime 共享拥有 Plugin 实体；后台资源直接由实体维护，
报告与算法排空后 Generation 才调用 Plugin::DrainResourcesUntil，失败及异常保留整代。
有效配置只保存在 PluginInstanceConfiguration.execution，登记广告不参与运行准入。

Compute Finish、Workflow Run 各自规范化一次作者候选；上层根据冻结合同建立成功值，正文所有权转换直接移动字段。
Workflow 在异常与结果规范化之后统一合并已观察到的子执行可能继续事实；父失败不能抹去该事实，
真实退出仍由原有租约和排空机制独立确认。
实际文件读取、内存副本、接收长度和停止竞争继续在资源使用位置维护。
作者上下文负责进度、窗口和失败策略的输入规则，内部账本维护状态与版本；阻塞后的取消和容量复核保留。
Workflow 的 InputReservation 从零额度建立，只有 Extend 成功才增加已持有字节；普通集合、惰性窗口和文件副本
沿用同一预留方式，零字节出站捕获仍持有父退出租约。
既有任务引用通过精确查找和实例关联处理；非空未知含畸形 taskId 返回未知，非空错误目标含畸形实例返回 InstanceMismatch；缺请求或必填字段仍按入口错误处理，
不会证明真实退出或授予重新执行权。
