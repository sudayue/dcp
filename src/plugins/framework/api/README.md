# 插件作者接口

本目录由 dcp_plugin_api 提供 Plugin、PluginExecutionConfig、PluginExecutor、PluginExecutionContext、
WorkflowContext 和 ExecutorOutcome。作者只链接该目标与自身业务能力，不需要链接宿主或执行机制。

具体插件从 Plugin 派生并实现实际需要的 Compute/Workflow 行为接口。一个实体拥有完整发布合同、
展示名、发布部署上限、业务实现及作者资源。构造只建立安全属性；InitializeResources 按有效配置
创建线程池、快照器、动态库等资源，DrainResourcesUntil 使用宿主首次停止期限排空。失败初始化的
部分资源仍归实体所有，不能用独立返回的执行器或资源闭包转移责任。

PluginContract 只有 release 和完整操作；PluginPublishedLimits 表达允许部署达到的五项上限。
PluginExecutionConfig.operations 是完整 EnabledOperation 子集及实际字节上限，另含共享活动数、
会话、队列和输入总额等有效预算。PluginAdvertisement 仅为注册投影。完整合同的 kind 必须实现对应
行为接口，只有实际启用 kind 才创建运行机制。空展示名仍合法。

接口不包含 RPC、数据库、登记线程或运行账本实现。WorkflowContext 借用当前工作流会话；
PluginCaller 与上下文不得跨线程或越过作者调用返回。候选结果由执行机制规范化，
统一运行时提交唯一最终结果。Plugin 的同一共享控制块覆盖业务、完成尾部与作者资源使用期。
