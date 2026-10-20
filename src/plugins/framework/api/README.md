# 插件作者接口

本目录由 `dcp_plugin_api` 提供 PluginExecutor、PluginExecutionContext、WorkflowContext 和 ExecutorOutcome，
以及 WorkflowContext 的普通函数实现。作者执行器只链接本目标和自身业务能力，不需要链接宿主或执行机制。

接口只依赖公共业务合同，不包含 RPC、存储、登记、线程或运行账本。WorkflowContext 借用当前工作流会话；
PluginCaller 与上下文不得跨线程或越过作者调用返回。候选结果由执行机制规范化，统一运行时提交唯一最终结果。
