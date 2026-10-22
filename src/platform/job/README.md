# Job：请求、排队与结果

JobService::InvokeRoot接收拥有输入正文和首次绝对期限的RootInvocationRequest，完整处理合同准备、结果空间预留、
目录复核、任务树接纳、排队、等待、取消竞争和结果读取。HTTP只适配协议并提供断连信号。
输入接管或销毁后、进入等待前通知一次归还HTTP正文持有预算；成功返回独立结果租约，由HTTP持有至实际发送尾部。
低层StartJob接收PreparedRootCall，供已有精确合同消费者使用，不作为公开根调用的编排入口。
StartJob 的 Pending 与结果预留由既有 butil::MakeScopeGuard 作用域回滚，只有派发队列接纳成功后取消回滚；
根任务冻结或入队失败及异常退出仍释放同一预留，不另外维护提交标记和专用守卫类。
JobRegistry 维护请求状态及结果原子发布，JobTable 保存值状态，JobExecutor 等待容量并尝试派发。
预取和降冷的异常在派发边界隔离，原正文继续保留；预取失败仍可从冷文件直接发送，不能让单次分配异常
穿过 brpc ExecutionQueue 回调并终止进程，也不能丢失后续派发和 Stop 排空。
结果存储由本模块拥有；业务完成与实际执行退出分别维护。

Job 单向依赖 Task，将 RootTaskAdmission 传给 TaskCoordinator；Task 不回读 Job 状态或结果存储。
PreparedRootCall 保留在 JobTypes，包含正文、冻结选择和绝对期限。根派发传递 RootExecutionCallbacks，
保持结果接收、完成和派发提交的既有时序；捕获保留至真实调用尾部。

值、状态与结果存储目标的职责以 cmake/DcpModules.cmake 为准；协议类型不进入 Job 值对象。
相关回归位于 test/platform/job，并由 platform suite 选择；跨模块完整投递回归位于 test/platform/task。

JobRecord 由 JobTable 维护互斥的待派发、运行、发布、成功和失败分支；State 只投影展示状态。
成功分支必有完整结果元数据；失败分支集中保存 ExecutionFailure、有限说明和失败阶段，不能混入成功结果。
BeginCompletion 在同一同步边界登记无正文完成证据，之后 Registry 才在锁外操作文件。
取消、停止和期限清扫从同一已知证据保留 NotStarted/MayContinue，不根据 Publishing 名称反推执行事实。
成功交付只证明业务返回；Task 的实际执行退出、传输排空和信用归还仍独立维护。
结果文件完整提交后，Registry 在表锁外按接纳时冻结的精确预留 token 提交留存索引，随后才提交成功元数据。
取消和超时可以在慢文件/索引操作期间先行终止 Publishing；旧写入、留存和释放不能影响随后同名的新预留。
结果 TTL 从首次留存提交的 UTC 起算，由 FileStore 的持久索引固定，JobTable 不再另算结果 TTL；
新结果留存期是 Registry 的启动配置，Table 只接收已提交的原始到期 UTC，不接收留存期配置。
单调时钟 expiresAt 仅为本次运行的展示投影，实际读取与清理按 expiresAtUtc 判断。
Registry 清扫同时驱动持久文件到期与失败删除重试；已有读取租约继续覆盖实际发送尾部，物理删除完成前不退额。
重启恢复文件留存、容量和原到期时间，JobTable 保持空，不恢复或重跑任务，也不新增结果下载入口。

GetJob 是只读的 Job 生命周期/结果观察，不再查询 Task 后回写执行进度。
执行进度由 Task 的准确绑定维护，Job 不保留另一份进度或把 Publishing/Complete 写入执行器的 stage 字符串。
当前没有任务回收后持久保留最后进度的业务需求，因而不新增完成消息字段或进度同步机制。
