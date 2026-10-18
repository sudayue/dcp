# 公共合同与任务通信全量设计审查

## 范围、基线与证据

正式审查基线 HEAD `7c0b94273963f69f6fabb8c9f5cfbfcda5452428` 加本轮实际工作区；立项初始HEAD为1466fcfc。
文件摘要和所有真实编译参数见
`build/verification/design-audit-2026-10-18/baseline.json`、`parse-results.jsonl`、`tu/`。
逐行读取 contracts 的全部 10 个 C++ 文件、六个公共 Proto、CMake/README；读取 transport 全部头、
ExecutionCodec.cpp 和 TaskInvocationClient.cpp。TaskStream.cpp/h 的完整成员、实现与尾部审查由
[流会话报告](transport-stream.md)及其独立台账接续，不将它作为未审范围重复计数。

[逐声明裁决](contracts-transport-ledger.jsonl)关联当前 AST 的 773 个非 Stream 声明，包含 52 个定义类型、
全部字段、枚举成员、自由/成员 API、特殊成员、参数、模板参数和别名。每项都有裁决；lambda 参数归最窄
词法 API，std::function 原型参数归所属端口类型，不把编译器隐式闭包当新增手写类型。
公共 Proto 的每个 message/enum/field/service/rpc 另见同目录协议台账。
以下结论均由当前代码重新取证；CT02 与旧 F11 重叠，但不复用旧报告作为当前证据。

## CT01 / P2 / 已运行复现：TaskOutcome 默认构造出不完整成功

位置：`src/transport/TaskExecution.h:71–74/109–116`。`value` 没有显式初始分支，variant 默认建立第一项
TaskSuccess，其编码为 Unspecified、实际回执为空，而 IsSucceeded/Code 直接报告成功。
ExecutionOutcome 和 TaskReport 都明确默认 ExecutionFailure，三种结果合同不一致。

实际消费者 `JobService.cpp:82` 的 WorkItem、`WorkflowRuntime.cpp:75` 的 ReadyItem 有默认成员；
当前正式路径在入队前提供完整结果，未发现 HTTP 已因此交付空成功，不能将值合同缺口夸大为线上必现。
但公共本地结果 API 允许无需成功构造入口就得到成功，后续新增消费者容易漏赋值。

最小整改：让 TaskOutcome 默认使用 ExecutionFailure，或在确无默认需求后删除默认建立入口；
优先采用与另外两种结果一致的失败默认，不增加状态机。保留合法零字节成功和 move-only 正文。

验收：默认构造不成功；成功必须具有明确编码和回执；合法空正文成功不被拒绝；WorkItem/ReadyItem、
Compute/Workflow/Job 及真实流消费者通过。临时探针消费实际头并复用 Payload 消费者的实际链接依赖，
输出 `default_succeeded=1 encoding=0 receipt_instance_empty=1`，退出 0；源、命令及日志见
`build/verification/design-audit-2026-10-18/contracts_probe.cpp`、`contracts-probe-command.json`、`contracts-probe.log`。
首轮缺 FileLease 链接依赖的失败已修正，没有用空析构桩替代生产实现。

## CT02 / P1 / 已运行复现：授权/绑定重复扣减本跳耗时

位置：`TaskInvocationClient.cpp:575–582/655–663`。两处使用 `startedAt + allowed - elapsed`。
`startedAt + allowed` 已保守计入本跳时间，再减 elapsed 会提前期限。
例如往返 600ms、远端返回剩余 1000ms，保守换算本应在回包后仍有约 400ms；当前期限却落在发起后 400ms。
ConfirmTaskBinding 还可能返回 nullopt 成功却输出一个已经过期的 deadline；ClaimExecution 会误报超时。

同文件 `OpenChildStream:488–494` 已采用正确的单次扣减。规则应统一，但不增加可漂移的第二份期限或时长字段。
最小整改为 `min(originalDeadline, startedAt + allowed)`，更新后以当前时刻复核；保持原期限只能收紧、
原任务只授予一次、丢包只查询原事实，不透明重试。

验收：真实 TaskRpcBinding fixture 覆盖 RTT 在返回剩余的一半和全部之间、原期限更短、零剩余、
响应丢失后原授权恢复；绑定与 Claim 两种角色都验证。

本轮以当前 TaskInvocationClient.cpp 直接重新编译，用临时 loopback RPC 服务延迟600ms并返回1000ms，
复用现有 TaskRpcBinding 消费者编译/链接依赖，两个角色分别调用后正常排空关闭。输出
`rtt_ms=603 confirm_success=1 confirm_deadline_expired=1 claim_timeout=1 drained=1`，退出0表示反例成立，
不表示缺陷已修复。源、实际命令及输出为 `deadline_probe.cpp`、`deadline-probe-command.json`、
`deadline-probe.log`，均位于本轮 build/verification 证据目录。未运行完整 RPC/系统回归。

## CT03 / P2 / 静态确认：通信状态持有死地址及重复构造校验

`TaskInvocationClient.cpp:236/256` 的 State.endpoint 只有构造赋值，整个 src/test 没有读取；
实际 Channel 在 State 构造中已用 endpoint 初始化。删除字段和赋值不会失去重新连接能力，路由地址仍由 Channel 拥有。

`ValidateTaskRpcBinding:56–59` 已要求 invokeChildStream 非空且合同正确，绑定构造后不变；
`InvokeTaskAsync:333–341`、`OpenChildStream:415–417` 再次检查空方法没有新增上下文，可删除不可达分支。
Confirm/Claim 的角色二选一检查仍必要，不能一起删除。

验收：非法缺方法/错服务/错消息在构造阶段拒绝；两种角色、调用取消、内联完成及关闭/尾部通过；
全 src/test 搜索不再有 State.endpoint 和这两段重复空方法分支。不新增 EndpointState/角色继承层。

## CT04 / P3 / 静态确认：交付编码 API 暴露过多同义上下文

`ExecutionCodec.h:79–82`、`.cpp:588–615` 的 WriteTaskReport 有六个显式参数；失败分支只需关联/报告/输出，
测试必须传 `{}, {}, {}`，成功分支则反复传 requestId/selection/outputEncoding/pluginInstanceId。
这些共同表达同一已冻结执行上下文，调用者需反查字段角色，且超过自有函数参数上限。

最小方案：逐调用点复用已有 TaskStreamContract 或 ExecutionAssignment，保持冻结回执校验；
仅在确无现成上下文可用时裁决边界拆分，不为凑参数数引入参数袋或转发 Wrapper。
失败不应被迫伪造成功合同；codec 不承担调度或结果政策。

验收：迁移 TaskStream、PluginTaskDelivery 和 CodecTest 全部消费者；错误关联、错误实例/版本/操作/编码仍被拒绝，
失败分支保留事实/外部码/诊断；接口不再需要成功合同占位空值，无额外正文复制。

## CT05 / P2 / 静态确认：部分枚举写入与读取不对称

`ExecutionCodec.cpp:20–32` 对未知/未指定编码返回 PAYLOAD_ENCODING_UNSPECIFIED；`WritePublication:351–358` 用二元条件把未知 kind/visibility
写成合法 Compute/Public；`WriteExecutionState:227–238` 对未知 phase 不拒绝，清空输出后留下未指定阶段。
读取端严格拒绝未知值，ToCode 也明确抛出未知枚举错误。写入端当前行为可能把错误内部值悄悄变成另一种有效合同。

正常广告在登记/装配已验证，尚无生产输入绕过这些入口的证据；本项是公开 codec 的错误表达缺口，
不称为已发生的权限绕过。修正无需再完整 Validate 广告：只对正在转换的枚举显式 switch 并在未知值处抛编码错误。
保持现有合法线上编号，不以 static_cast 或二元回退表达多成员关系。

验收：每个合法枚举保持字节/语义往返，未知 kind/visibility/phase/encoding 明确失败且不输出假成功/假Public；
错误码映射、登记/报告领域一次验证、正式消费者依赖保持。

## CT06 / P3 / 静态确认：公共协议入口文档仍描述领取模型

`src/contracts/protocol/README.md:13/31–36` 仍列 FetchTask/QueryTaskOffer/FetchTaskStream、fetch_id 恢复和长轮询；
实际 task_execution.proto 只有 PluginTaskService 的 Claim/Report/Query 和 PluginExecutionService.ExecuteTask。
`TaskInvocationClient.h:40` 仍称绑定确认发送输入长度，而 Assignment 长度字段已删除。
`src/README.md:10–18` 仍列不存在的 modules、plugins/acoustic 和声学Proto及装配次序，
实际 `src/CMakeLists.txt:1–7` 仅装配 infra/contracts/transport/plugins/platform，声学实现位于 FastAcoustic/fastaf。
`ExecutionOutcome.cpp:3`、`NodeTypes.h` 等旧角色术语在改动所属行为时同步核对，不扩大到历史归档。

整改：按当前 ExecuteTask 直接交付、唯一附件流头、固定实例结果配置、原授权/原结果查询确认重写现行说明。
验收对照实际 service/method descriptor 和正式消费者，不恢复旧 RPC，不为纯文档新增镜像测试。

## CT07 / P3 / 可选简化：同一 RPC 资源拥有结构重复四次

`TaskInvocationClient.cpp:115–139/418–424` 的 Authorization<T>、AuthorizationQuery、ControlCall<T>、局部 Handshake
均由 permit/request/response/controller 组成，并要求相同的析构顺序。不同的是请求/响应消息类型，
没有不同运行职责。已有两个模板，不需要再建基类或服务。

可将现有拥有模板收敛成单一 `RpcCall<Request, Response>`，作为 State 的私有资源值；
若完整消费者评估未能减少真实维护重复，可保留并记录理由，不以类数量验收。
保留 Permit 第一成员、Controller/消息先析构、最后归还登记的实际顺序。

验收：Confirm/Claim/恢复查询/报告/取消/中转握手全部真实尾部通过，
CloseInvocations 后控制通道仍可用，阻塞回调不能提前让 WaitDrained 成功；不得增加运行时间接调用。

## 主要保留裁决与完整行为

- 发布身份、实际实例能力和实时预留不是同一事实。limits 是配置上界，capabilities 是实际配置，
  目录在途计数是动态占用；不能因都叫 maxRunning 就只留一个数。
- ExecutionBinding 的 task/root/control/node/plugin 五身份分别隔离父子范围和进程代次；
  ExecutionReference 用于已有记录的一次授权，不携带正文或重复执行配置。
- requestId 在建立子任务前用于父作用域取消与关联，taskId 在记录建立后定位执行；二者不能按字符串类型合并。
- ExecutionSuccess、TaskSuccess、TaskDelivered 分别拥有字符串、内存/文件载荷、仅交付事实；
  合并会迫使文件转换成大字符串或用空成功冒充元数据。共同失败值已统一，继续保持。
- ExecutionFact、ExecutionPhase、terminalCode、stopReason 各有独立来源；超时通知不证明算法或通信尾部退出。
- PluginVersion 的调用内 string_view/数组是借用计算值；数字串比较支持大版本段，不用固定整数包装。
- TaskRpcBinding 描述符是进程级稳定借用，构造检查角色二选一；不用虚基类使 Platform 与宿主互链实现。
- Call 的通知权和 transport 阶段独立；done 在通知后保留到真实捕获结束；State.calls 只存弱取消能力，
  Permit 拥有 State，避免环并保证析构尾部最后归还。逐成员原因均在台账中，不按 shared_ptr 个数删减。
- 公共 Proto 的 oneof 区分成功/失败、状态/未知/错误；未知不能当未启动或完成。
  剩余期限在线上是毫秒，本地是绝对 steady_clock，不能把任一 RPC 往返刷新为新窗口。

本轮已实际运行 CT01 临时消费者和 CT02 真实本跳 RPC 探针；未运行完整模块回归，不把已存在的测试源码或历史通过当本轮验证。
协议/所有权变更的具体消费者和失败条件已逐项列出，后续整改应按完整行为批次同步验证。
