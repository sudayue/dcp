# 公共线上合同

Platform 与插件使用固定的 `dcp.{common,execution,workflow,task,node}` package 和服务名。
九份正式合同均为普通 `.proto`，直接交给 protoc；C++ 适配层直接使用对应命名空间，无版本别名。
版本唯一来源为 `cmake/DcpRpcVersion.cmake`，只生成 `dcp/ProtocolVersion.h` 的 `dcp::protocol::kRpcVersion`，
打包元数据共用该定义。升级只改版本定义及发生语义变化的接口/消费者，不修改文件名、命名空间和目标名。
业务值和插件作者接口不引用生成协议；codec 的 C++ 命名空间为 `dcp::protocol`。

插件 `BeginPluginRegistration`/`RegisterPlugin`、节点 `RegisterWorker` 和反向 `WorkerProbe` 的请求及响应携带 `protocol_version`。
双方严格检查等于本机版本；缺失值为 0，也必须拒绝。接收方在解析广告、预留登记票号、反向探测或更新目录前检查，
发起方在接纳成功响应前检查。此规则负责版本隔离，不能以固定服务名相同或消息解码成功推断兼容。
心跳、任务和实例广告不重复携带版本；仅已接入的准确实例通过现有会话/绑定检查继续通信。
公共协议按功能集中维护，共六个 Proto，分别生成不带版本后缀的 dcp_protocol_<文件主名> 目标。
共享类型独立；登记消息可单独复用，其他三个功能将消息和服务放在同一文件。

| 功能 | 消息文件 | 服务文件与接口 |
|---|---|---|
| 共享值 | execution_types.proto | 编码、执行选择、绑定、错误与必要确认，无服务 |
| 插件登记 | plugin_registration_messages.proto | plugin_registration_service.proto：BeginPluginRegistration、RegisterPlugin、PluginHeartbeat、ClosePluginRegistration |
| 任务执行 | task_execution.proto | 同文件：PluginExecutionService.ExecuteTask；PluginTaskService 的执行权、投递查询/确认 |
| 执行生命周期 | task_lifecycle.proto | 同文件：ExecutionControlService 的 CancelExecution/QueryExecutionState，ExecutionReportService 的 ReportExecutionState |
| 工作流 | workflow.proto | 同文件：InvokeChildStream、CancelChild |

登记为 Begin → Commit 两阶段。`BeginPluginRegistration` 以 endpoint、instance_id、attempt_id 申请目录生成的 session_id，
只创建固定 10 秒、受当前并发和预算限制的待提交会话，不发布路由；仅在待提交会话仍有效时，
同 attempt 重试复用原票据且不刷新期限。过期记录删除后，同一 attempt 可重新 Begin 获得新票据，
原票据仍然无效；不永久保存 attempt 幂等历史。
`RegisterPluginRequest.instance` 携带冻结发布与实例能力，并以 session_id 提交；未知、过期或旧目录票据直接拒绝。
同票据同声明的重复提交幂等，不隐式续租或重置在途额度；同端点激活时作废其他待提交会话，不能抢占已有有效会话。
`PluginHeartbeat` 与 `ClosePluginRegistration` 均核对 endpoint、instance_id、session_id；旧会话不能续租或注销新登记。
正常停止主动 Close；崩溃后同端点重启可能等待旧租约失效，默认从最后一次心跳起 15 秒。不向插件反向探测。
失效登记及完整广告从目录和后续快照移除，仅真实未结束调用保留必要信用及预算；同 UUID 重新握手延续未归还信用。
本合同隔离旧会话，不永久禁止历史 UUID 重新握手，也不要求 watchdog 参与授权。
Platform 内部 node_control、node_execution、task_control 与公共协议同步版本，分别归 node/execution/task；
WorkerProbe 仍属于内部节点协议。
ConfirmTaskBinding 由控制侧核对已有绑定，ClaimExecution 由执行节点交付一次执行权，语义和服务独立。
所有运行组件整套升级，不混用旧公共或内部协议。
登记与节点报告共用实例广告编解码，版本只保留在握手外围，不进入广告或运维数据。
不注册历史带版本的服务名，旧进程在登记/节点接入阶段失败；PayloadHeader 只声明正文长度，不携带或比较内容摘要。
查询缺少必填字段返回 INVALID_ARGUMENT，本跳接收实例失配返回 INSTANCE_MISMATCH；非空未知 taskId 的正常缺失分别
使用 UNKNOWN 或 unknown=true，不额外要求 taskId 符合 UUID 文本格式。查询错误保持 MAY_CONTINUE，不证明未启动、确认成功或真实退出。
子调用及子取消的关联 ID 在 RPC 接收边界检查非空及 128 字节上限；内部按原值匹配，不限制字符集合。

容量字段 max_input_size、max_result_size、max_queued_size 的单位为字节；remaining_timeout 的单位为毫秒。
Assignment/ChildTaskHeader 不携带输入长度或按次结果预算。唯一输入 PayloadHeader 由拥有正文的来源生成，
随建流 RPC 的 request_attachment 传递；适配器在选实例、准入和文件预留前解析一次，流内不再发送第二份输入头。
结果上限采用所选实例已登记操作的固定配置，SelectedOperation 逐跳返回该事实，不继承父结果预算。

PublishTask 将绑定交付到执行节点，节点直接向准确插件实例调用 ExecuteTask；子任务通过 InvokeChildStream 中转。
插件完整接收输入后领取一次执行权。领取响应丢失只查询原 task 的 AUTHORIZED 状态，不重发领取或计算。
绑定确认、执行权领取和流握手只允许收紧原绝对期限；本跳发起时刻加远端剩余毫秒，不能重复扣除耗时。
输入和结果正文通过本次有界流交付；DeliveryOutcome 只保存真实结果回执/编码/长度或有限失败事实。
结果完整接收后确认并主动回报；RESULT_RECEIVED 允许恢复确认有限元数据，RESULT_CONFIRMED 表示确认已接纳。
结果接管、结果确认与真实执行退出分别表达；通信关闭或取消确认不能证明 Drained。

正文流在握手时绑定本次任务；帧头仅保存长度，编码使用冻结合同，正文保持有界原始块和背压。
成功交付摘要保存实际回执、编码与长度，正文由最终调用方拥有；结果分支采用 oneof，缺失分支明确拒绝。

Proto 不包含 codec、Channel、线程、文件和生命周期实现，不由纯 C++ 值目标传播。
各文件由 DcpProto.cmake 唯一生成，显式声明 import 与源依赖；共享类型和登记消息不依赖服务文件。

PluginPublication.display_name 保留为可空展示元数据，最多512字节，允许控制字符。
字段不参与执行选择或授权，实际显示由JSON/终端各自转义。静态身份Schema版本独立于此协议版本。

PluginOperation 不再携带计算/编排种类，原字段 4 和名称 kind 保留。所有操作通过同一执行入口处理。
v14 删除三个活动许可 RPC 及专属消息；计算准入、等待子调用时让出和恢复均使用插件本地额度。
max_running 仅作为实例容量广告保留，不新增活动数同步。关闭新调用后仍保留原任务投递查询、取消及退出报告。
v16 引入有期限的登记会话及主动注销，删除对永久端点/UUID 历史集合的依赖。
升级和回退须 Platform 与所有插件停机后整套重新构建，旧任务不重放；HTTP v4、Model ABI 和数据库格式保持原样。

v17以uint32 output_encoding_mask传递单operation的有限输出能力集合（bit0 JSON、bit1 Protobuf、bit2 Binary）；
0或未知位拒绝，output_encoding保留为默认值且必须属于集合。HTTP发现仍以output_encodings数组展示；
TaskAssignment.selected_output_encoding冻结本次输出，ChildTaskHeader.requested_output_encoding表达可选期望。
已有SelectedOperation.output_encoding及结果encoding字段继续表达本次已选编码。
待选择的非HTTP根/子调用可使用操作默认；正式TaskAssignment缺失或未知selected_output_encoding一律拒绝，不在下游补默认。候选结果仍只交付字节。
Platform与插件须同步重编，Model ABI保持不变。

v18追加PayloadEncoding::kCbor、Proto CBOR=4及输出能力bit3；已知mask=15，原有编号保留。
FastAcoustic发布JSON输入、CBOR默认且唯一输出；HTTP v4不变，所有RPC进程同步升级，v17握手拒绝。
静态身份Schema12不变；运行投影独立推进到15以接受新编码值。
