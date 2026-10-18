# 传输测试手写实体补充审查

审查当前两个 integration 源中的全部手写夹具、局部类型、字段、辅助API与回调参数，以及
ExecutionCodecTest 的 Assignment 构造辅助函数；测试正文/断言由 support 台账另逐例登记。
本报告不将 GTest 宏生成实体算作手写设计，不将测试源码存在算作运行通过。

`tests-transport-ledger.jsonl` 共286符号：18定义类型（12 class、5 struct、1 enum）、73字段、
2枚举成员、51成员API（含11构造、7析构）、4自由函数、133参数及5别名/using。
`tests-transport-self-check.json` 保存3文件SHA和逐ID覆盖结果。

- EchoService 的延迟输入与完成权同锁维护，ReleaseResult 在锁外通知；执行次数、通知次数和正文存储来源
  是三个观测事实。注入标志在发起RPC前固定，不因是bool而强行合成领域状态机。
- RelayService/RelayHop 与 DirectRelay 通过真实RPC和TaskRelay检验冻结前后权限、转发背压及
  观察器隔离。DirectRelay 故意让complete抛异常有具体用例，不能为了简化删除这条异常边界。
- Call/Completion 的共享promise只接首值，原子计数仍记录重复通知；future就绪不代表真实关闭或捕获释放。
- RawCall 不可复制、移动时旧stream id失效，析构等待on_closed保证handler借用期；
  CorruptResultService同样关闭并等待。CorruptResultConsumer必须绕过正常codec手写坏帧，才能检验
  截断结果、非法失败码与不能提前ACK的信任边界。
- DirectDeliveryStreamTest.cpp:471–483 的 ReleaseOnExit 是有必要的门闩守卫，显式Complete与析构
  共用一次释放权，ASSERT提前返回仍可解开回调；TaskStreamTest.cpp:610–619的Capture专门观察尾部析构。
  两者原先被机械清单误标宏生成，已恢复为手写并逐成员审查。

新增证据合并既有 **SP06/P2**：TaskStreamTest.cpp:317–332、RelayHop:272–278，
DirectDeliveryStreamTest.cpp:167–177及DirectRelay:593–597，均在WaitDrained失败的EXPECT之后
继续销毁借用对象/文件资源。包含捕获this和FileStore借用的路径，失败收尾不能仅留下断言。
未复现UAF，不称为当前生产崩溃。整改应停止来源、保证真实尾部或安全保留活资源；
验收用阻塞回调/ACK和迟到完成覆盖超时收尾，不擅自关闭其他使用者共享的通信服务。

本轮执行逐实体读取、AST来源/符号对账和JSON检查；没有运行传输功能测试、网络故障或Sanitizer。
