# 插件执行管理

PluginRuntime 是唯一业务入口和最终结果提交者。ComputeRuntime 管理有界计算队列与真实线程尾部，
WorkflowRuntime 管理工作流会话、等待和恢复；两者共享 admission/activity/tracker。
ChildCallGateway 持有必要数据与通信能力，PluginRuntimeRpc 只拥有协议资源。

逻辑结果、业务返回与 Drained 是独立事实；回调锁外交付且只交付一次。
执行、输入、完成捕获和来源借用均结束后才归还相应资源；额度与停止信号由实例共享。

统一入口与 Compute 各自持有独立的 RuntimeDrain；请求对象以 RAII 租约保活对应的真实尾部。
租约声明在输入、完成捕获和执行退出租约之前，最后析构；最终退出报告返回后才能确认排空。
等待沿用首次停止的绝对期限，不将准入额度、业务终态或已发送完成通知当作尾部退出。
