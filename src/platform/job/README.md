# Job：请求、排队与结果

JobService::InvokeRoot接收拥有输入正文和首次绝对期限的RootInvocationRequest，完整处理合同准备、结果空间预留、
目录复核、任务树接纳、排队、等待、取消竞争和结果读取。HTTP只适配协议并提供断连信号。
输入接管或销毁后、进入等待前通知一次归还HTTP正文持有预算；成功返回独立结果租约，由HTTP持有至实际发送尾部。
低层StartJob接收PreparedRootCall，供已有精确合同消费者使用，不作为公开根调用的编排入口。
JobRegistry 维护请求状态及结果原子发布，JobTable 保存值状态，JobExecutor 等待容量并尝试派发。
结果存储由本模块拥有；业务完成与实际执行退出分别维护。

Job 单向依赖 Task，将 RootTaskAdmission 传给 TaskCoordinator；Task 不回读 Job 状态或结果存储。
PreparedRootCall 保留在 JobTypes，包含正文、冻结选择和绝对期限。根派发传递 RootExecutionCallbacks，
保持结果接收、完成和派发提交的既有时序；捕获保留至真实调用尾部。

值、状态与结果存储目标的职责以 cmake/DcpModules.cmake 为准；协议类型不进入 Job 值对象。
相关回归位于 test/platform/job，并由 platform suite 选择；跨模块完整投递回归位于 test/platform/task。
