# 插件执行管理

PluginRuntime 是唯一业务入口和最终结果提交者。ComputeRuntime 管理有界计算队列与真实线程尾部，
WorkflowRuntime 管理工作流会话、等待和恢复；两者共享 admission/activity/tracker。
ChildCallGateway 持有必要数据与通信能力，PluginRuntimeRpc 只拥有协议资源。

逻辑结果、业务返回与 Drained 是独立事实；回调锁外交付且只交付一次。
执行、输入、完成捕获和来源借用均结束后才归还相应资源；额度与停止信号由实例共享。
