# Task：任务树与执行协调

TaskTree 维护根/子关联、冻结发布、期限和取消规则；TaskCoordinator 维护节点绑定、预留及执行与传输退出事实。
根和子任务共用目标预留及发布入口。节点执行客户端、TaskControlRpc、RPC 支持、绑定和内部 Proto 同归本模块。

RootTaskAdmission 仅保存 requestId、冻结 RootSelection、绝对期限和输入长度，不拥有 Job 请求或结果存储。
TaskCoordinator 接纳后从自己的记录取得执行合同；TryExecuteRoot 接收正文及 RootExecutionCallbacks。
回调可同步完成，完成捕获与结果接收工厂的寿命保持到真实调用尾部；派发失败仍按原规则回滚。

Task依赖Node目录和TaskExecutionPort，不引用Job。TaskPublication拥有出站正文流、准确实例通道和子流准备完成权；
本地和RPC调用共同使用PrepareChildStream，不经TaskControlRpc调用业务。TaskControlRpc保留入站Relay和协议适配。
combined使用完整LocalTaskExecutionPorts调用ExecutionPublication，control经NodeExecutionClient发布。
协调器在启动前绑定一次；取消异常按目的地隔离，不能跳过其他目标或从失败推导执行已经退出。
Task 值、状态、transport、RPC 支持及绑定分别编译，避免执行侧使用协议绑定时引入控制任务状态。
公开 RPC；公共合同位于 contracts/protocol。操作不区分计算与编排，合法已绑定且未关闭的父任务都可发起子调用。
根/子派发只预留存活会话及有界任务记录；子调用硬容量不足明确失败，计算活动由插件在领取执行权后自行管理。
子任务准备中的记录信用在同一账本锁下接纳，由既有 `butil::MakeScopeGuard` 覆盖准备作用域，
成功、拒绝和异常退出都在锁内归还并唤醒排空等待者，不另建局部资源守卫类型。
树深度、每树数量和全局准备记录容量不足直接返回 Unavailable，不通过异常改写为参数错误；
子身份索引由局部回滚守卫覆盖正常拒绝及异常，树与执行绑定提交后才保留。
孩子索引在提交前按几何增长预留，受每树任务上限约束，既避免宽树逐项重分配，也保留强异常保证。
NodeExecutionClient 区分已完整接管的业务结果与本地合成的发布失败；前者保留原始执行事实，
后者才查询原任务。补查得到的 Drained 按原节点实例交给 TaskCoordinator，与主动退出报告共用同一账本，
本跳通信排空后才退预留。父任务 Drained 不能抹去业务错误中仍可能继续的子执行事实。

相关回归位于 test/platform/task，由 platform suite 选择，覆盖接纳、根/子调度、投递、取消、通道退役与退出。
构建目标和依赖以 cmake/DcpModules.cmake 为准，验证入口见 docs/verification.md。

任务树的待绑定意图在一次绑定提交时替换为完整 TaskExecutionBinding；树、运行附件和 Call 共享该不可变描述，
不再分别保存可变的发布、操作、assignment 和目的地副本。稳定 taskId 是树索引身份，绑定时核对一次；
逻辑期限上界仍由树维护，本跳通信期限可继续收紧。运行附件只管理预留、取消和独立退出事实。
绑定内的执行阶段单调推进，以 Drained 表达执行已退出；通信尾部独立记录，两者齐备才归还预留。
退出幂等回执在绑定发布前预分配身份字符串，回收时移动至有界缓存，不修改冻结绑定，也不在析构路径分配。
