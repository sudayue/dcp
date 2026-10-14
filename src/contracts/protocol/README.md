# 公共线上合同

Platform 与插件共同遵循 RPC v10；package 和 service 唯一确定版本，消息不重复携带 protocol_version。
公共协议按功能集中维护，共六个 Proto，分别生成不带版本后缀的 dcp_protocol_<文件主名> 目标。
共享类型独立；登记消息可单独复用，其他三个功能将消息和服务放在同一文件。

| 功能 | 消息文件 | 服务文件与接口 |
|---|---|---|
| 共享值 | execution_types.proto | 编码、执行选择、绑定、错误与必要确认，无服务 |
| 插件登记 | plugin_registration_messages.proto | plugin_registration_service.proto：RegisterPlugin、PluginHeartbeat |
| 任务执行 | task_execution.proto | 同文件：FetchTask、QueryTaskOffer、FetchTaskStream、ClaimExecution、ReportTaskResult、QueryTaskDelivery |
| 执行生命周期 | task_lifecycle.proto | 同文件：ExecutionControlService 的 CancelExecution/QueryExecutionState，ExecutionReportService 的 ReportExecutionState |
| 工作流 | workflow.proto | 同文件：InvokeChildStream、CancelChild |

登记直接提交冻结发布与实例能力并续租，不向插件反向探测。Platform 内部 node_control、node_execution、
task_control 同步 v10，分别归 node/execution/job；WorkerProbe 仍属于内部节点协议。
ConfirmTaskBinding 由控制侧核对已有绑定，ClaimExecution 由执行节点交付一次执行权，语义和服务独立。
所有运行组件整套升级，不混用旧公共或内部协议。
RegisterPlugin 直接接收 PluginInstanceAdvertisement，登记与节点报告共用实例广告编解码。
虽然 package/service 仍为 v10，旧 RegisterPluginRequest 的线格式已退出，旧登记进程不能混跑。
查询的非法 UUID 返回 INVALID_ARGUMENT，本跳接收实例失配返回 INSTANCE_MISMATCH；正常缺失分别
使用 UNKNOWN 或 unknown=true。查询错误保持 MAY_CONTINUE，不证明未启动、确认成功或真实退出。
子调用及子取消的关联 ID 为 1～128 字节的 ASCII 33～126，非法取消不会占用任务树取消记录。

自有字段不含单位后缀：input_size、max_input_size、max_result_size、max_queued_size 为字节，
remaining_timeout 与 wait_timeout 为毫秒。单位写在 Proto 注释中；此次改名保留原字段编号、
类型和二进制编码，生成 C++ 访问器及 Proto JSON 字段名同步迁移。

PublishTask/FetchTaskStream/InvokeChildStream 握手只传合同、身份、长度、预算和期限。
输入和结果正文通过本次调用的有界流交付；DeliveryOutcome 仅传结果元数据或失败事实。
插件长轮询领取后完整校验输入，再取得一次执行授权；结果完整接收后确认并主动回报。
领取响应丢失按原 fetch_id 查询，执行权领取响应丢失查询原 task 的 AUTHORIZED 状态，不重发领取或计算。
结果接管、结果确认与真实退出分别表达；RESULT_RECEIVED 允许恢复确认有限元数据，
RESULT_CONFIRMED 表示确认已经接纳。通信关闭或取消确认不能证明 Drained。

正文流在握手时绑定本次任务；帧头仅保存长度/SHA-256，编码使用冻结合同，正文保持有界原始块和背压。
成功交付摘要保存实际回执、编码与长度，正文由最终调用方拥有；结果分支采用 oneof，缺失分支明确拒绝。

Proto 不包含 codec、Channel、线程、文件和生命周期实现，不由纯 C++ 值目标传播。
各文件由 DcpProto.cmake 唯一生成，显式声明 import 与源依赖；共享类型和登记消息不依赖服务文件。
