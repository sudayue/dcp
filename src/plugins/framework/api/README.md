# 插件作者接口

本目录由 dcp_plugin_api 提供 Plugin、PluginExecutionConfig、PluginExecutionContext 和 ExecutorOutcome。
作者只链接该目标与自身业务能力，不需要链接宿主或执行机制。

具体插件只从 Plugin 派生，必须实现唯一的 Execute(request, context)。直接计算、调用其他插件和汇总
结果可以在同一次执行中组合；操作只发布名称和输入/输出编码。一个实体拥有完整发布合同、
展示名、发布部署上限、业务实现及作者资源。构造只建立安全属性；InitializeResources 按有效配置
创建线程池、快照器、动态库等资源，DrainResourcesUntil 使用宿主首次停止期限排空。失败初始化的
部分资源仍归实体所有，不能用独立返回的执行器或资源闭包转移责任。

PluginContract 只有 release 和完整操作；PluginPublishedLimits 表达允许部署达到的五项上限。
PluginExecutionConfig.operations 是完整 EnabledOperation 子集及实际字节上限，另含共享活动数、
会话、队列和输入总额等有效预算。PluginAdvertisement 仅为注册投影。活动许可由执行节点在同一个
同步边界内原子约束节点总并发和准确实例并发；等待子调用时让出，恢复业务前重新取得。空展示名仍合法。

PluginExecutionRequest 通过 framework 状态层实现拥有输入，Input() 的借用在 ReleaseInput() 后失效；
ReleaseInput() 同步释放正文与预算，作者不得异步借用。候选结果随内存租约移动，不能复制候选所有权。
接口不包含 RPC、数据库或登记线程实现。PluginExecutionContext 借用当前执行会话；
PluginCaller 与上下文不得跨线程或越过作者调用返回。候选结果由执行机制规范化，
统一运行时提交唯一最终结果。Plugin 的同一共享控制块覆盖业务、完成尾部与作者资源使用期。

作者销毁阶段工作缓冲后，可调用 context.ReduceWorkingMemoryTo(bytes) 缩减当前执行的工作与候选结果预留；
该入口不能增长额度，不包含独立原文租约，缩减后仍须覆盖全部存活对象及后续结果分配。
Runtime 保留最终结果所需租约并随正文转交，作者不得通过阶段结束通知提前释放仍被借用的存储。
