# TaskStream 全实现与逐成员设计审查

基线为 HEAD `7c0b94273963f69f6fabb8c9f5cfbfcda5452428` 加根端已冻结的未提交改动。本报告逐段阅读当前 `src/transport/TaskStream.cpp` 全部2628行和 `TaskStream.h` 全部265行；同时核对现行 transport README、平台的真实装配和两份流集成测试。未修改生产代码、正式测试或协议，未运行本模块功能测试。旧F12/F13/F14只作为检索输入，下述结论重新核对当前实现。

本域台账 `transport-stream-ledger.jsonl` 覆盖两文件的40个定义类型（包括局部 Completion、FinishTail、私有状态与枚举）、118个字段、32个枚举成员、161个成员API、10个自由函数；255个参数按所属API保留签名及逐参数语义，别名和常量单独或随所属类型登记。第三方及公共协议的前置声明不作为本模块定义类型。覆盖完成仅表示审查闭环；下面整改仍未实施，静态路径不能冒充运行复现。

## 当前问题与最小整改

### ST01 / P1：来源裸关闭路径绕开既有失败政策（静态确认）

`TaskStream.cpp:1232-1280` 的 `Session::Impl::on_closed` 在锁内领取来源完成权，然后在1254-1258直接 `Deliver(source->complete, TaskOutcome::Failed(...))`。普通 `Fail` 在735-739先应用 `ClassifyFailure`、再由Complete竞争完成权，裸关闭没有相同处理。真实消费者 `src/platform/execution/NodeExecutionRpc.cpp:294-307` 安装 `task->ClassifyFailure`；`NodeExecutionService.cpp:1220-1239` 仅对TransportFailure/InstanceMismatch准确摘除对应实例并转Unavailable，Timeout不作此转换。因此裸关闭得到TransportFailure时可能遗漏既有实例政策；Fail与on_closed并发时，分类副作用和最终完成原因也尚未由同一完成权约束。

整改须统一来源Fail、主动Cancel和on_closed：先在同一锁内领取一次完成权并保存确定原因，随后锁外利用已持有的CallbackTail快照分类和交付一次；on_closed已移出roles，不能重新依赖活跃roles。分类异常保留原失败，已经输掉完成权的入口不能再执行分类副作用。不能再次调用 `Fail` 竞争已经关闭的状态，也不能把主动取消误当远端失联。验收补“有效握手、未完成结果、远端裸关闭”及Fail/Cancel/on_closed竞争，断言分类至多一次、complete一次、TransportFailure准确摘除和Unavailable、Timeout保原码、主动Cancel不误摘健康实例、closed一次及所有捕获在真实尾部释放。源级接口和v12帧无需变化。本轮未运行该复现。

### ST02 / P2：已绑定握手校验剩余期限却不收紧本地流期限（静态确认）

`TaskStream.cpp:1445-1473` 统一校验握手 `remaining` 合法，1451取现有bound合同；只有selected子调用分支在1463使用 `min(originalDeadline, startedAt + remaining)`。`BoundTaskResponse` 分支仍保留原合同期限，之后 `BindContract` 精确匹配成功并 `StartInput`。一个原期限5秒、握手返回剩余1秒的已绑定请求仍可让本地发送/接收资源等到旧5秒。

这不证明执行节点延长算法授权，节点仍维护自己的期限；缺口是本地通信截止未消费已验证的事实，且与README的逐跳期限规则不一致。最小整改是在拥有型握手内部提供明确的仅收紧截止入口，并在bound/selected两分支统一取较小值。不能直接放宽公开 `BindContract` 已绑定精确匹配规则，不额外保存一份可漂移截止，也不再重复扣除RTT。验收覆盖bound/selected两分支返回较短、相等、超长、零期限和握手耗时，断言不刷新原执行窗口、较短期限确实终止本地流。无线上字段变化。

### ST03 / P2：主动中转关闭复用“拒绝回复保活”路径（静态确认，有对端行为前提）

`TaskRelay::Close`（2484-2497）和Session `Cancel`/`Cancellation`（2605-2617）调用同一 `Impl::Fail`。在已经Forwarding、尚未Reported且上游Open时，`Fail:2304-2306` 只要写失败帧成功就进入 `RejectHandshake:2251-2267`；此路径只关闭下游，保留上游供读取错误。若上游不消费失败/不主动关流，主动Close仍保留登记和捕获直到原合同期限，`WaitDrained:2499-2509` 无法按关闭意图及时排空。

握手拒绝保留上游有真实兼容原因：过早StreamClose会让brpc用EREQUEST覆盖具体拒绝。应保留该边界，区分“尚须交付握手拒绝”和“本端主动终止/停止”：主动关闭领取一次失败通知后关闭两端，等真实on_closed及转发/回调尾部；对自然远端失败是否保留有限失败交付等待另设明确上界，不沿用整个执行期限。验收增加不消费错误帧且期限很长的真实上游，直接调用Relay.Close/Session.Cancel，断言有界排空；同时原握手拒绝错误码可读、通知一次、在途转发安全及捕获析构顺序不退化。现有 `TaskStreamTest.cpp:1089` 的取消用例包含正常响应的Source，不能覆盖不配合上游前提。本轮未运行该复现。

### ST04 / P3：删除无消费者状态和空协议构造包装（精简候选）

`Outgoing::schema`（TaskStream.cpp:296）只由 `Queue:857` 写入，发送工作项只消费payload、terminal和size。输入编码由冻结合同维护，结果编码已在terminal元数据；删除schema字段及Queue同名参数，同步修改Send/StartInput调用即可，不能删 `StreamContract::InputEncoding`（BeginReceive仍用）。

`Impl::Control:610-615` 只构造空Frame返回，调用方仍自行填各事件，没有维护公共关联事实。直接在各调用点构造Frame，删除该成员，不新增Builder/Factory。`TaskStream::Execute`（TaskStream.h:94）没有src/test消费者，与ExecutorCallbacks.execute签名重复，可删除未使用别名；公开C++源码使用方需一次兼容检索，v12不受影响。验收编译所有当前TaskStream消费者并跑既有输入/结果、ACK和拒绝测试，不为这些机械删除新增镜像测试。

## 保留裁决与规则合理性

1. 保留ClientCall/ServerCall内variant：待发送Payload、正在接收Receiving及无正文Stage互斥，删除variant改成独立optional会增加非法组合。ClientCall.m_handshake是独立元数据RPC寿命，不从流阶段推导；Close同时取消在途CallId必须保留。
2. 保留ServerCall.kWaitingConfirmation与有限50ms失败/确认尾部：完整结果已发送后等待ACK不同于算法仍可执行；`DirectDeliveryStreamTest.cpp:537` 明确覆盖执行期限后到达ACK仍保留原结果元数据。不能因“已到期”重写已经发送的业务终态，也不能把这50ms解释成执行窗口延长。
3. 保留Source.complete/resultReceived/closed，Executor.resultReady/resultConfirmed/closed，Relay.returned/resultReceived/complete各自的事实。成功元数据、完整本地接管、对端ACK、真实通信关闭、真实算法退出互不等价。缺ACK不能重放正文或算法。回调组按角色拆分有具体必需职责，不需要再拆每个回调对象或引入继承。
4. 保留State的sessions/handshakes/workers/callbackTails与Outgoing、ReceivePermit、Worker/Tail的RAII：登记移除不证明正在执行的回调捕获/正文/Channel已经析构。必须先释放真实资源再归还排空计数；不能合并为一个“active bool”或仅数Session。Snapshot的Relay.senders实际映射forwarding虽需读文档，但目前运维调用和测试能解释，不增加专用层级来消除一个复用名字。
5. 保留StreamContract不可变共享快照和显式Bind规则：跨回调读整个选定合同，原子替换同一快照避免分别更新编码/实例/期限产生混合选择；纯值验证接收显式now，锁/时钟在外围。已绑定exact-match是反回写边界，ST02只能走受控握手收紧路线。
6. 保留TaskRelay两端Endpoint及Connection::kAttaching：brpc创建/接受与关闭回调可交错，不可仅用INVALID_STREAM_ID代替连接过程。中转只逐块背压，不拥有完整Payload，不应复用TaskStream的完整文件接收状态或把两类会话强行统一。
7. 保留Dispatch合同、回调、open职责组合：真实 `ExecutionRuntime.cpp:99-107`、`PluginInvocationRpc.cpp:124-139`、`TaskControlRpc` 消费已准备转发及完成责任，open冻结下游选择后才能ConfirmHandshake。它不是无行为参数袋，不能因字段少就拆散或因std::function就增加Interface。

## 消费者、夹具与验证边界

| 范围 | 已核对的消费者/断言 | 夹具与保留/缺口裁决 |
|---|---|---|
| 真实平台装配 | NodeExecutionRpc.cpp:285-327；ExecutionRuntime.cpp:99-107；PluginInvocationRpc.cpp:124后；TaskControlRpc准备/完成 | 角色政策、接收工厂、任务及取消端口捕获有实际尾部；不可把“回调已返回”当资源释放。 |
| TaskStreamTest.cpp全部测试与夹具 | 头缺失/空输入479；绑定533/936；拥有握手582；捕获608；容量924；重入850；排空863；超时888；多跳1057；取消1089 | EchoService/RelayService是真实brpc受控端，用参数模拟失败有必要；保留对原合同和完整字节断言。ST01裸关闭政策、ST02较短bound期限、ST03不消费对端仍缺直接覆盖。 |
| DirectDeliveryStreamTest.cpp全部测试与夹具 | 大正文229；错误实例265；短结果399；握手失败418；尾部442；回调异常503；期限后ACK537；多跳648；恶意失败692 | CorruptResultConsumer手写帧故意越过正常Codec，才能检验恶意边界；不能因“不像生产”删除。DirectRelay将complete故意抛异常再观察独立observer，正确验证异常隔离；正常对端收尾不能证明不配合对端及时Close。 |
| 外部类型/协议 | TaskExecution普通值、TaskReport有限元数据、v12帧由根端contracts/transport审查认领 | 本域核对所有使用入口及不变量，未重复登记外域定义；协议校验和完整正文提交顺序保留。 |

本轮仅做只读全实现/消费者审查、AST覆盖对账和JSONL合法性检查；没有运行TaskStream功能测试、TSan、网络故障探针或完整构建。平台目录探针结果在platform.md，不能外推为本模块通过。ST01—ST04均是待整改项。
