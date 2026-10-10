# contracts — 公共业务值合同

维护 Platform 与插件共同遵循的精确实现、operation/schema、执行载荷、任务绑定、结果、退出事实和数据引用。
ExecutionPayload、DataReference、PayloadSchema、PayloadEncoding 和 PluginDescriptor 保持在同一纯值目标，避免循环依赖。
PayloadSchema 使用独立窄头文件。ExecutionPayload 私有 variant 区分 InlinePayload 与 DataReference，
每个分支只维护一份 schema；引用转拥有字节及 inline 发布使用明确的转换方法，保持 schema 和真实长度。
候选 inline 结果仍可暂缺 schema，由 PrepareExecutionResult 在提交前补齐；字段有效性由信任边界校验。
RPC v5 保留现有外层/引用 schema 字段，解码继续核对二者一致，编码从同一 C++ 分支生成它们。
ExecutionOutcome 是公开值结构，以 ExecutionSuccess/ExecutionFailure 互斥分支表达结果；共同 message
及分支字段直接读取，不再通过逐字段访问器转发。成功分支拥有载荷与回执，失败分支拥有诊断和外部错误码。
ExecutionFact 表达未说明、未启动或可能继续，不能组合成互相冲突的两个 bool，也不代表真实排空。
构造入口拒绝失败分支的成功码；计算消费者及提交边界复核公开输入。状态码从分支推导，移动结果只转移所有权。
Job 记录、节点目录、容量预留和投影快照继续归所属业务，不扩充为所有值类型的集合。

ExecutionTarget、PluginSelection、DataReference 与 PluginInstanceAdvertisement 使用完整值的
`==/!=`；实例广告包括展示名、端点、完整定义和启用能力，列表保持顺序语义。
发布定义的兼容比较仍使用 IsSamePluginDefinition，容量/启用子集匹配仍使用 MatchesPluginAdvertisement；
它们与完整值相等的含义不同。回执与选择跨类型复核保持显式，不构造临时字符串值来缩短比较。

PrepareExecutionResult 在提交前校验候选结果并建立完整输出 schema 与实际实例回执；
ValidateExecutionResult 为持有冻结合同的边界复核提供同一规则。二者不提交终态、不发布数据、不证明执行退出。
业务服务仍分别决定取消、授权与真实资源释放。公共端口只是值接口，不拥有 RPC、线程或组件。

目标允许无状态基础校验，不依赖 data、transport、Platform 或插件宿主实现。
协议类型和生成头不进入作者接口。该目录不新增可安装 SDK。

protocol 子目录保存公共线上合同并使用独立生成目标；dcp_execution_contract 仍为纯 C++ 值目标。
公共 Proto 的生成头只供通信适配，不能通过值目标向插件作者接口传播。

任务执行以 taskId 唯一标识，不再使用 TaskScope 或独立 scopeId。ExecutionRequest 的可选 taskId
表示已派发任务，rootTaskId 仅承担根归属；执行实例元数据由 ExecutionInvocation 和所属授权记录维护。
父关系、深度、操作类型与逻辑关闭状态由 Platform 的 TaskTree 维护，不随调用传递完整快照。
ExecutionState 只报告任务身份与有界执行事实；取消、状态报告及实例校验不依赖调用者自报的树关系。
