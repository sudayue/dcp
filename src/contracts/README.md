# contracts — 公共业务值合同

维护 Platform 与插件共享的发布身份、operation/schema、业务载荷、执行绑定、正式结果、退出事实和数据引用。
PluginRelease、PluginMetadata、PluginOperation、PluginCapacity 与 PluginCapabilities 表达独立共享值。
完整插件定义及宿主启用规则属于 plugins/framework/PluginDefinition；平台发布记录及目录准入属于
platform/node/PluginPublication。contracts 不维护完整描述中心、实例策略或目录准入。

PayloadSchema 的基础校验独立于插件定义；DataReference 使用同一 schema 值，并校验身份、长度与摘要格式。
数据容量、读取、完整性校验、发布与撤销由 data 管理，不在引用合同中限定存储容量。
ExecutionPayload 私有 variant 区分内联与引用；Schema() 借用当前分支的唯一 schema，替换分支后借用失效。
引用分支保存一份 DataReference 与可选消费凭证。载荷不可复制，TakeConsumption() 只转交一次消费权并
保留只读引用，MakeReadOnlyReference() 不复制凭证。普通读取不撤销发布权。

ExecutionRequest 只包含 requestId、operation 与算法输入。ExecutionCall 表达未绑定调用申请；
ChildInvocation 表达父任务来源与路由约束；BoundExecution 表达经过选择的完整执行绑定。
ExecutionAuthorization 只携带合同、身份、期限、预算与真实输入长度，不拥有输入字节。
任务树、容量预留、授权状态、取消和实例生命周期由 Platform 与插件运行时管理。

插件执行器返回 framework/ExecutorOutcome 候选结果；候选不包含实际实例回执。
PluginRuntime 按自身冻结合同补齐输出 schema、核对结果并建立正式 ExecutionOutcome。
正式成功分支拥有完整载荷与必需回执；失败分支拥有错误码、诊断与执行事实。
ExecutionFact 表达未说明、未启动或可能继续，不代表真实排空。
公共值仅校验自身基础约束，不负责结果提交、数据发布或运行生命周期。
IsNewerProgressRevision 仅比较修订号；身份、终态及状态更新规则由所属有状态模块维护。

公共 Proto 位于 protocol，使用独立 dcp_protocol_*_v6 生成目标；ExecutionV6Codec 位于 transport。
协议类型和生成头不进入纯值目标或插件作者接口。模块不依赖 data、transport、Platform 或插件宿主实现。
