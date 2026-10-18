# 插件与FastAcoustic测试手写实体审查

审查日期：2026-10-18。快照基线：`7c0b94273963f69f6fabb8c9f5cfbfcda5452428`及工作区已有改动。只写审查材料，未修改测试/生产源码，未提交，未启动新服务或运行测试。

## 覆盖与边界

完整读取对应手写类型、字段、辅助API及构造/释放/失败路径，并追踪实际测试消费者，共22个C++文件、9,128行。按修正后的support-symbols.jsonl筛选test/plugins/、test/FastAcoustic/且origin=handwritten：**926符号**，包括48类型、149字段、202成员/自由API、482参数、43个alias/using、2个静态常量。参数归所属API；266个隐式lambda/函数类型参数以owner_api_ref和所属TestBody关联。局部RegistrationGate、Cleanup、ReleaseOnExit、CompletionCapture、Scope和ReleaseGate均已审，未被GTest生成分类掩盖。

`tests-plugins-ledger.jsonl`逐项保存symbol_id、具体裁决/理由/源证据/所有权/消费者。`tests-plugins-self-check.json`对账无缺失、额外或重复符号，源码SHA无漂移。两个参数化生成函数、参数及dummy变量共4个符号已由根端改为gtest_generated，正确排除手写分母。TestBody测试正文、GTest生成节点及文件manifest仍由support代理统一维护；读取消费者不等于本报告重复认领测试正文，也不等于测试运行通过。

## SP07 · P3 · 测试辅助API表意与固定输入简化

`test/plugins/model/unit/ModelExecutorTest.cpp:58-82`的WriteModelInfo有7个显式参数。逐参结论：

| 参数 | 真实用途 | 裁决 |
|---|---|---|
| name | 所有调用均test_model | 固定为夹具基线，删除形参 |
| modelVersion | 所有调用均V1.5 | 固定为夹具基线，删除形参 |
| functionName | 两ABI、alternate、错误、超额、抛异常的真实.so符号 | 保留 |
| signature | string_ref/cstr/unknown等ABI值 | 保留 |
| includeSignature | 唯一false用例在:192验证缺键采用默认ABI | 保留缺键与非法值区别 |
| maxPayloadSize | :101、234等独立输入边界 | 保留 |
| maxResultSize | :101、169、246等独立结果边界 | 保留 |

最小改法是直接删两个无变化输入，剩5参；不用新参数袋、JSON依赖或仅转发Wrapper。进一步用optional表达ABI缺键只作候选，必须保留“缺键/非法字符串/显式值”的差别。修改声明、实现和全部调用，跑既有ModelExecutor/包/ABI消费者；不能只改函数签名。

`test/plugins/framework/unit/PluginRuntimeTest.cpp:145-168`的Execute接受BoundExecution，却经ExecuteTask(metadata,input)后在PrepareTask重新给now+1s，丢掉原invocation.deadline。最小改法是显式把原deadline传给ExecuteTask（3参仍≤5），或收窄辅助输入使其不再承诺持有整份请求。当前AuthorizationShortenedDeadline通过authorize主动缩短，仍是有效用例；不把这个辅助局限描述成生产期限错误或现有用例已经假通过。整改后用明确短传入期限验证作者未进入。

## SP10 · P2 · 失败断言路径没有先回收受控线程/门闩

确认控制流一：`test/plugins/framework/unit/ComputeRuntimeTest.cpp:284-289`先创建joinable std::thread，再在:285对WaitEntered做ASSERT。若断言失败，GTest立即从TestBody返回，跳过:288的Release和:289的join；已结束但未join的thread同样joinable，其析构触发std::terminate。`:299-311`、`:370-383`存在同类顺序，`:466`也应核对不协作执行的释放责任。

确认控制流二：`test/plugins/framework/integration/RegistrationSessionTest.cpp:327-337`的std::async任务在停止查询回调内执行released.wait。:334的进入断言失败，或:336的重启断言失败，会跳过:337的release.set_value。waiting future声明晚于release promise，提前返回时future先析构并等待任务结束，promise尚不能析构/放行，形成失败路径死锁。不是把正常业务期限当成可以终止任意测试回调。

最小整改：复用既有失败清理写法，在致命断言前先建立放行/join的作用域责任；或先记录观察值，失败分支先Release、join/排空，再报告断言并返回。保留原阻塞窗口和真正状态断言，不以放宽timeout掩盖失败。对应原测试在成功/取消/超期场景仍须成立，再故意让进入条件/等待超时，确认进程正常报告失败、线程不terminate、future不死锁且资源回收。

`WorkflowRuntimeTest.cpp:1590-1626`阻塞Cleanup捕获也有ASSERT可跳过release，需要同组核对；不将其未经运行的所有调度组合一概称为必挂。CaptureGate仅保留“借用对象必须覆盖析构尾部”的审查约束：release promise析构可使shared_future就绪，因此没有采用此前已撤回的“CaptureGate提前退出必永久挂死”说法。

## 保留正例

- `InputSnapshotWriterTest.cpp:193-207/323-337`的PausedWriteLogger在writer之后声明，析构先Release门闩再恢复logger，ASSERT提前退出也能让真实IO尾部收敛；entered/released是不同事实，不能因两个bool删除一个。
- `PluginRuntimeRpcTest.cpp:93-102`和`PluginTaskDeliveryTest.cpp:135-167`的TearDown先放行作者，再关闭接纳和服务、等待通信/运行真实尾部，最后释放owner；GatedExecutor裸指针是观察借用。
- `WorkflowRuntimeTest.cpp:72-115`的WorkflowFiles与aliasing shared_ptr共享同一目录owner，结果必须经过正式receiver取得额度；不为去shared_ptr改成提前清理的裸指针。
- `ComputeRuntimeTest.cpp:609-618/816-829`的ResultExecutor.observedLimit有明确读取断言=5，应保留；只看前一个用例会误判死字段。
- ModelLibrary的真实.so测试保留malloc/strdup和异常后已写输出指针的回归；不能替成纯string mock后声称证明free/动态库实际尾部。
- `ModelProcessTest.cpp:107-167`进程owner先TERM、有界Wait，必要时KILL+waitpid，`ReleaseGate:710-714`另为非协作算法写文件放行；等待结果与进程回收不是同一状态。
- `PluginHostLifecycleTest.cpp:50-54`函数静态授权测试节点已在所属API审查，任务UUID逐次生成、报告等待取本次计数基线；不存在因此自动要求拆成生产Manager的理由。

本轮仅源码语义审查及JSON/AST/SHA自检查。未运行故障注入、CTest、Sanitizer或完整构建；后续SP07/SP10实施必须验证真实失败清理，不能以符号全覆盖替代行为验收。
