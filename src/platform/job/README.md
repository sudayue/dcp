# Job：请求、排队与同步结果

JobService::InvokeRoot 接管原始输入与绝对期限，处理合同准备、任务树接纳、排队、等待及取消竞争。
输入接管或销毁后、进入等待前归还 HTTP 正文持有额度。成功时移动交付完整内存结果和同一份 MemoryLease，
HTTP 持有至实际发送队列的最后引用释放；同步调用退出时释放尚未移交的结果。

JobRegistry 与 JobTable 在同一同步边界维护接纳代次、唯一完成权、任务状态及结果交接。
JobTable 只保存有限元数据，不拥有大正文。Registry 在接纳时建立一次接收槽；接收声明到达后，
校验编码及长度并通过 PayloadReceiver::BeginMemory 在分配前取得统一内存预算。
预算不足、重复接收或已结束任务明确失败，不回退文件，不向失败或取消任务发布部分正文。

完整结果及实际发布、操作、插件实例回执核对后，Registry 在锁外核对内存归属，
锁内复核期限及代次，并同时发布成功与完整正文，不保留文件提交的中间状态。AcquireResult 只移动领取一次，移交后不再持有正文。
取消、超时及停止可先行终结任务；迟到的接收和回调不能覆盖终态或同名新接纳。
成功及失败元数据各自有界清理，但不保留一小时结果、不创建结果文件或 SQLite 留存索引。

JobExecutor 只维护队列、派发与在途尾部；没有最终结果写盘线程。
排队输入仍可独立预取或降冷，失败保留原正文；它与最终结果的内存交接职责独立。
Job 单向调用 TaskCoordinator；计算返回、调用完成、真实执行退出和传输排空分别维护，
逻辑终态或 HTTP 返回不得提前释放仍被使用的执行资源。

Start/Close/Stop 串行化且幂等。Close 停止接纳并取消排队，Stop 等待派发与回调实际排空；
不得在这些完成回调内调用 Stop。HTTP 的发送尾部由 application 按依赖顺序独立排空。

相关回归位于 `test/platform/job/`；完整投递与 HTTP 发送回归位于 `test/platform/task/`、
`test/platform/api/` 和 `test/platform/application/`。通用文件存储的持久模式回归位于 `test/infra/storage/`。
