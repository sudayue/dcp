# contracts — 公共业务值合同

Platform、插件、通信适配共享同一份业务值，按完整功能集中维护：

| 入口 | 职责 |
|---|---|
| PluginContract | 发布身份、operation、编码、完整定义、实际能力、广告、Model 组合键和共同匹配规则 |
| ExecutionCall | 正式输入、完整绑定、首次下发 Assignment 和后续 Reference |
| ExecutionOutcome | 正式结果、失败构造/事实、实际回执和只含元数据的 TaskReport |
| ExecutionState | 返回/退出阶段、停止原因、有限进度及版本规则 |
| PluginVersion / ValueFormat | 发布版本排序及共同文本格式规则 |

PluginDefinition 由 release、displayName、operations、limits 组成；PluginAdvertisement 组合定义与
PluginCapabilities。宿主、平台及 Codec 直接使用这些值，不另建同形描述或字段快照。
共同 Validate、完整相等和能力匹配只在这里维护；完整相等包含展示与容量，HasSameReleaseContract
只比较发布身份和有序操作合同。目录租约、路由、负载、授权及冲突处理由业务服务维护。
来源分类已删除；adapter 仅用于静态身份和具体加载，不进入公共合同、RPC、HTTP 或运维投影。

逻辑身份使用拥有型 std::string；ValidatePluginRelease、ValueFormat 和 MakeModelPluginId
集中维护字段校验、文本格式和 Model 组合身份。HTTP 的 acoustic 别名在入口转换为 dcp.acoustic。
ExecutionRequest 的 inputData 及 ExecutionSuccess 的 resultEncoding/resultData
表达拥有型原始字节与结果编码；两者仅可移动，成功结果另持有实际实例回执。
本地文件载荷属于 payload；纯值合同不持有路径、文件句柄或运行时消费权。
ValueFormat 维护标识的共享文本格式；PluginVersion 维护简写、预发布及构建标记的语义排序。
ValueFormat 同时维护 1～128 字节、ASCII 33～126 的调用关联 ID，子调用和取消复用同一规则。
PluginOperation 唯一维护 inputEncoding/outputEncoding，缺失与未知编码拒绝；Payload 不拥有编码。
operation.kind 选择 Compute/Workflow，visibility 约束根入口与内部子调用，实例 enabledOperations 单独维护实际启用能力。
Public 可由根入口或子调用访问；Internal 需有效 Workflow 父任务，跨插件还须声明依赖，不能用启用列表替代该边界。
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
任务树、状态更新、线程和生命周期不进入公共合同。

数据成员不含单位后缀。inputSize、maxInputSize、maxQueuedSize 和 maxResultSize 使用字节，
线上 remaining_timeout 使用毫秒，由协议适配器从本地绝对期限计算；公共调用不保存逐次时长。
maxQueued 仍表示任务数量，与 maxQueuedSize 的排队输入容量分别约束。

所有值仍属于单一 dcp_execution_contract 目标，不依赖 payload、transport 或宿主实现。
公共 Proto 在 protocol 按登记、任务执行、生命周期和 Workflow 独立生成 RPC v12；Codec 属于 transport，生成头不传播到插件作者接口。
不新增可安装 C++ SDK，不保留旧头文件或兼容别名。

ExecutionFailure::Create 与 ConfirmNotStarted 集中维护失败码/执行事实的构造和冲突规则。
ExecutionOutcome、TaskReport、transport 的 TaskOutcome 和 framework 的 ExecutorOutcome 直接组合该失败值，
各自保留成功正文/交付元数据的所有权，不能互相冒充。RPC 错误直接读写 ExecutionError。

当前共 10 个 C++ 文件；调用和状态只有声明/值内联，无额外 cpp。唯一实现目标仍为 dcp_execution_contract，
ExecutionCall 只依赖 PluginContract；ExecutionState 复用 ExecutionOutcome 的 ExecutionCode。
没有旧聚合头或兼容转发，也不按每个值类型创建独立目标。保留六个公共 Proto 文件，包与服务统一为 v12。
