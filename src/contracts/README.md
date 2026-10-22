# contracts — 公共业务值合同

Platform、插件、通信适配共享同一份业务值，按完整功能集中维护：

| 入口 | 职责 |
|---|---|
| PluginContract | 纯发布身份、完整 operation/编码合同、Model 组合键和精确选择 |
| PluginRegistration | 发布部署上限、完整启用操作、实例冻结广告及共同匹配规则 |
| ExecutionCall | 正式输入、完整绑定、首次下发 Assignment 和后续 Reference |
| ExecutionOutcome | 正式结果、失败构造/事实、实际回执和只含元数据的 TaskReport |
| ExecutionState | 返回/退出阶段、停止原因、有限进度及版本规则 |
| PluginVersion | 发布版本排序规则 |

PluginContract 只保存 release 和完整 operations，Validate 不依赖展示、部署预算或运行状态。
同版本的业务合同一致性只比较完整合同；发布上限和展示不同的实例可以共存。

PluginPublishedLimits 表达发布或模型包允许部署达到的上限，包含 maxActiveExecutions、
maxQueuedTasks、maxQueuedInputBytes、maxInputBytes 和 maxResultBytes，默认全零并在可信边界校验。
它不表示实例实际配置，也不参与同版本业务合同判等。maxQueuedTasks 为零允许关闭排队，
此时保留非零字节预算仍合法；允许排队时对应字节上限必须为正。

EnabledOperation 直接持有完整 PluginOperation 和实际单次输入/结果字节上限。
PluginAdvertisement 保存完整 contract、可空 displayName、publishedLimits、enabledOperations
以及实际 maxActiveExecutions/maxLiveSessions，是一次实例的注册事实。启用项的名称与编码
必须与完整发布的同名操作相等，实际配置不能超过发布上限。Runtime 的有效配置由宿主独立维护；
广告只从插件属性和有效配置生成，不反向充当作者定义或执行配置。

displayName 最多 512 字节，不影响选择或授权；instanceName 维持独立实例展示规则。
FindOperation 直接返回完整启用项；CheckCapabilities 消费已经 Validate 的广告，区分不存在合同、
未启用操作和输入越界。成功查询只扫描启用表，缺少启用项时才查询完整合同以确定失败原因，
不由调用者重新关联两张操作表。广告校验复用发布操作位置记录启用项去重，不建立持久索引。
完整广告相等覆盖展示、发布上限、启用顺序及实际活动/会话容量。
目录租约、路由、实时负载、授权和实例冲突由业务服务维护。发现列表使用独立投影表达在线启用子集，
不能剪裁 PluginContract 后继续宣称它是完整合同。
来源分类已删除；adapter 仅用于静态身份和具体加载，不进入公共合同、RPC、HTTP 或运维投影。

逻辑身份使用拥有型 std::string；登记维护名称的非空和字节上限，调用按目录中的身份精确匹配。
MakeModelPluginId 只归一化类型、数字 ID 并拼接身份，是否登记由静态目录查询确定。
HTTP 的 acoustic 别名在入口转换为 dcp.acoustic。
ExecutionRequest 的 inputData 及 ExecutionSuccess 的 resultEncoding/resultData
表达拥有型原始字节与结果编码；两者仅可移动，成功结果另持有实际实例回执。
本地文件载荷属于 payload；纯值合同不持有路径、文件句柄或运行时消费权。
PluginVersion 维护简写、预发布及构建标记的语义排序。
requestId 由 DCP 生成，内部按不透明值关联；RPC 入站只检查必填和 128 字节上限，不再逐字节扫描字符格式。
PluginOperation 唯一维护 inputEncoding/outputEncoding，缺失与未知编码拒绝；Payload 不拥有编码。
操作统一通过插件实体的 Execute 执行；注册操作均允许根调用和合法父任务的子调用，跨插件调用无需依赖授权。
实例 enabledOperations 单独维护实际启用能力；不提供调用的业务步骤保留为未注册的内部实现。
PluginSelection 只保存完整发布与操作。最高在线发布的冻结映射及 PreparedRootCall 属于 Platform，
公共调用不携带任务树策略；HTTP 准备到树接纳使用同一份映射。

ExecutionRequest 只含 requestId、operation 和 inputData，供已选择的正式执行使用。
ExecutionAssignment 只含精确选择、完整绑定和关联 ID；本地 deadline 与正文由拥有型任务维护。
输入长度只存在于建流 RPC 附件的 PayloadHeader，本地流上下文缓存解析值；结果上限来自实际实例的固定操作配置。
ExecutionReference 只含任务、插件实例和节点实例 ID，领取一次执行权引用已有任务记录。
PluginOperationRef 表达逻辑插件与操作；待选择的子调用传输请求属于 transport 的 TaskStreamChildRequest。
WorkflowCall 属于插件 framework，直接拥有待选择子调用字节；父来源申请和完整绑定分别表达。
首次下发交付建立任务所需事实；后续领取使用任务引用。正式成功拥有有效载荷与实际实例回执，
失败拥有错误码、诊断和执行事实；候选结果留在插件 framework。返回、取消和真正排空分别表达。
TaskReport 只记录交付的编码、真实长度、回执或失败，TaskOutcome 在 transport 持有本地正文。
ExecutionReceipt、ExecutionFailure、TaskDelivered 和 TaskReport 的完整相等在此维护，包含说明和全部失败事实；
冻结合同匹配、容量、错误码归一化及通配规则仍属于各自业务入口。
任务树、状态更新、线程和生命周期不进入公共合同。

新发布/注册值中的 *Bytes 明确使用字节，maxQueuedTasks 使用任务数量；调用合同既有 inputSize、
maxInputSize 和 maxResultSize 同样使用字节。线上 remaining_timeout 使用毫秒，由协议适配器从本地
绝对期限计算；公共调用不保存逐次时长。v13 的 definition.limits 继续映射发布部署上限，
enabled_operations 映射完整启用项的名称和实际字节预算，max_running 映射实例实际活动容量。
解码在协议边界一次关联完整发布合同，随后业务直接消费完整启用项。

所有值仍属于单一 dcp_execution_contract 目标，不依赖 payload、transport 或宿主实现。
公共 Proto 在 protocol 按登记、任务执行、生命周期和子调用独立生成 RPC v13；Codec 属于 transport，生成头不传播到插件作者接口。
不新增可安装 C++ SDK，不保留旧头文件或兼容别名。

ExecutionFailure::Create 与 ConfirmNotStarted 集中维护失败码/执行事实的构造和冲突规则；
Create 只接受明确的合法失败码，成功码、未知状态码和未知执行事实均拒绝。
正式成功回执的操作名与发布操作统一限制为 1～128 字节。
ExecutionOutcome、TaskReport、transport 的 TaskOutcome 和 framework 的 ExecutorOutcome 直接组合该失败值，
各自保留成功正文/交付元数据的所有权，不能互相冒充。RPC 错误直接读写 ExecutionError。

合同与注册拆分为各自头和实现，调用和状态只有声明/值内联。唯一实现目标仍为 dcp_execution_contract，
ExecutionCall 只依赖 PluginContract；ExecutionState 复用 ExecutionOutcome 的 ExecutionCode。
没有旧聚合头或兼容转发，也不按每个值类型创建独立目标。保留六个公共 Proto 文件，包与服务统一为 v13。

ExecutionActivityRequest 将准确任务引用与非零递增序号关联，ExecutionActivityState 表达等待、取得或释放的许可事实。
ExecutionActivityResult 只包含许可状态或 ExecutionActivityError；后者组合 ExecutionFailure 与说明，
不接受拥有业务成功正文的 ExecutionOutcome。协议适配仍读写现有 ExecutionError，完整保留错误元数据。
许可申请、查询和释放属于任务控制合同；单次执行权、活动许可和真实退出分别确认，不使用许可状态推断业务终态。
