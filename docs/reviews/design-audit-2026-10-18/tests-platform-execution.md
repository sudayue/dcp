# Platform job/execution 手写测试实体审查补充

以当前HEAD `7c0b94273963f69f6fabb8c9f5cfbfcda5452428` 加已冻结改动为基线，读取 `test/platform/job/` 和 `test/platform/execution/` 全部 `origin=handwritten` 定义。最新AST对账842/842项，20文件、42个定义类型、207字段、4枚举成员、118成员API（含构造/析构）、35自由函数/模板、404参数、2模板形参；别名/using/常量也逐项关联。台账107条，包括TestBody内7个新补分类的手写局部类型。GTest生成树和TestBody主体由support另行审查，本域完整读手写定义、构造、收尾，并核对相关真实调用片段，不以生成名或符号计数代替语义判断。

## SP11 / P2：部分SetUp失败会让TearDown掩盖原错误

静态确认以下明确路径，未运行故障注入：

- `execution/integration/ExecutionOutcomeFlowTest.cpp:110` 首个master.Start断言失败立即返回；streams直到129才创建，TearDown215却无条件解引用 `m_plugin.streams`。
- `job/unit/JobServiceTest.cpp:60` RuntimeDb.Initialize断言失败立即返回；workers直到63才创建，TearDown111无条件解引用 `m_workers`。
- `job/unit/TaskCoordinatorTest.cpp:47/58/59` 任一早期Start/登记断言失败，tasks直到72才创建，TearDown77无条件解引用 `m_tasks`。

最小整改是按已经完成的装配阶段进行可空安全的逆序收尾；保留真实关闭/排空顺序，不能只把断言降为EXPECT后继续运行未装配对象。验收逐个在上述阶段确定性失败，原断言应清晰报告，TearDown无崩溃/挂起，已启动线程、监听和目录均回收。测试修复不改变生产合同。

## SP10 / P2：个别辅助器缺少失败分支有界收敛

`execution/unit/PluginInvocationRpcTest.cpp:156` 用非fatal EXPECT检查3秒等待，157仍无条件 `result.get()`；若完成回调缺失，测试进入无限等待，后续客户端/流/Server关闭及捕获释放不能执行。`execution/integration/PlatformExecutionLifecycleTest.cpp:279-304` 的 `PublishNative` 直接future.get，也没有测试自己的等待上界。

同文件341以async发起实际阻塞算法，348对Channel.Init作fatal ASSERT，屏障只在379释放。若该断言失败，屏障Release被绕过。异步发布可由原5秒通信期限收敛，但算法仍卡在屏障；随后真实宿主Stop无法完成退出，PluginHostApp.cpp:31-35析构还会在Stop失败时触发进程失败退出，不能将这条路径简单写成future永久等待算法。`FakeMasterControl::WaitForRegister:149-153` 也无有限等待，登记未进入会卡主测试线程。

保留受控算法屏障和通信尾部，补栈上释放守卫、有界等待及明确错误返回。超时后须先请求关闭并完成实际尾部，再销毁回调借用的栈计数/服务器；不能简单抛异常遗留悬挂引用。验收人为阻止回调/登记、故意让门控后断言失败，测试在自身上界内报告并回收，不只依赖CTest外层强杀。

正例是ExecutionInstanceTest.cpp:461-472、516的ACK ReleaseOnExit，NodeExecutionClientTest.cpp:485-497的查询ReleaseOnExit，以及TaskDeliveryTest.cpp:295-307的回调释放守卫；这些局部类型虽小，却表达具体失败路径所有权，应保留。

## SP07 / P3：无消费者字段、重复事实与误导参数

- `execution/integration/PluginExecutionTest.cpp:48-49/78` ByteExecutor私有descriptor只构造写入；Execute只回显输入。删字段和构造参数，正式宿主仍持有独立发布定义。
- 同文件149-152/281的fixture Channel只有Init、无任何RPC消费者；真实任务由NodeExecutionClient发布。删字段及初始化。
- `job/unit/JobServiceTest.cpp:39-44/79` Call.target仅聚合初始化，后续完成/输入断言只消费invocation/done。删目标副本；固定TaskExecutionPort签名保留，可匿名忽略该参数。
- `job/unit/TaskCoordinatorTest.cpp:102-109` ExecuteRoot.deadline显式丢弃；真实期限已在AdmitRoot冻结。删该参数，同步所有调用者。Issued.deadline:211和invocation.deadline同次复制，唯一738断言可直接读invocation.deadline，删除冗余字段。

最小整改只简化现有夹具，不增加参数袋/Factory/Interface；必要构造、真实能力、准确身份、计数和故障门控保留。验收编译这些测试消费者并运行对应组，尤其原deadline、完整输入、双事实信用和实例隔离断言不变。当前未实施整改。

## 其余保留与边界

场景配置的removed/mayContinue/rejectBeforeExecution/executorException/combined是独立测试轴，不是生产状态机的非法bool组合；保留字段并在新调用需要时用具名场景设置，不机械增加枚举类。TaskServiceLifecycleTest的结果接管、退出查询、来源确认和捕获尾部分别有消费者，不能删成一个完成位。ReceivedAcknowledgementGate的terminal/received/release表达不同因果时刻，ReleaseOnExit的幂等位防重复set_value，有明确必要性。JobRegistry的StorageGate使用真实系统调用wrap，只在指定操作前阻塞，证明IO不占业务锁；不能用fake成功结果替代。局部抛复制异常Completion验证准备异常发生前原完成责任仍可回收，也不应改为生产故障开关。

本轮只读测试源码并写审查文档/台账；没有运行这些测试、异常注入、Sanitizer或全仓构建。已有平台目录与早回调探针属于生产域证据，不能作为本测试域通过证据。各文件SHA与AST逐项覆盖见 `tests-platform-execution-self-check.json` 和ledger首条manifest。
