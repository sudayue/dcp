# 插件作者接口

本目录由 dcp_plugin_api 提供 Plugin、PluginExecutionConfig、PluginExecutionContext 和 ExecutorOutcome。
普通计算包含 <dcp/plugin/Plugin.h> 并链接该目标。有子调用的代码显式包含 <dcp/plugin/Workflow.h>。
使用日志时额外链接 dcp_plugin_log；消息由宿主后端写入。

具体插件只从 Plugin 派生，必须实现唯一的 Execute(request, context)。直接计算、调用其他插件和汇总
结果可以在同一次执行中组合；操作只发布名称和输入/输出编码。一个实体拥有完整发布合同、
展示名、发布部署上限、业务实现及作者资源。构造只建立安全属性；InitializeResources 按有效配置
创建线程池、快照器、动态库等资源，DrainResourcesUntil 使用宿主首次停止期限排空。失败初始化的
部分资源仍归实体所有，不能用独立返回的执行器或资源闭包转移责任。

PluginContract 只有 release 和完整操作；PluginPublishedLimits 表达允许部署达到的五项上限。
PluginExecutionConfig.operations 是完整 EnabledOperation 子集及实际字节上限，另含有效活动执行额度。
会话、队列、正文信用和子调用窗口由内部 PluginRuntimeConfiguration 持有。
PluginAdvertisement 由运行时从配置和发布属性生成。计算活动额度由插件运行时代次
唯一的本地门禁约束；等待子调用时让出，恢复业务前重新取得。空展示名仍合法。

PluginExecutionRequest 由作者 API 目标提供纯字节所有权，Input() 的借用在 ReleaseInput() 后失效；
ReleaseInput() 同步释放正文，作者不得异步借用。
request.selectedOutputEncoding 是接纳前冻结的本次输出，作者必须生成该表示；操作的 outputEncoding 仅为默认值。
单operation可声明多种输出能力，ExecutorOutcome仍只交付字节，Runtime按本次冻结值标记结果。候选结果随正文移动，不能复制候选所有权。
接口不包含 RPC、数据库或登记线程实现。PluginExecutionContext 借用当前执行会话；
PluginCaller 与上下文不得跨线程或越过作者调用返回。候选结果由执行机制规范化，
统一运行时提交唯一最终结果。Plugin 的同一共享控制块覆盖业务、完成尾部与作者资源使用期。

作者直接维护算法工作对象的生命周期，运行时不估算或预留工作空间。
最终正文按移动所有权转交，通信尾部结束后才释放。输入、结果、会话、队列及并发限制继续生效。

作者请求不公开准入租约、内部 Payload 或输入转移接口。运行时只注入不透明输入寿命；
正文销毁后才归还信用，移动和显式 ReleaseInput 保持此顺序。
宿主在本次 Execute 的栈上保活内部 PluginContextPorts，上下文同步借用端口直到析构。
外部通过 Execute 参数消费上下文，默认空上下文供适配测试。
