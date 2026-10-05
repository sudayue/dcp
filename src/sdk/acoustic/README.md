# acoustic SDK 实现

SDK 3.0 只协调一次完整计算：公开请求适配、按业务计划展开任务、调用准备、提交 HTTP v2 Job、窗口与期限、回执槽位、失败收敛和公开结果装配。
公开消费者包含 `dcp/acoustic/AcousticClient.h`，使用 `find_package(DcpAcoustic 3 REQUIRED)` 和 `dcp::acoustic`。
公开纯值头及共享 DatasetSelection 随 SDK 安装，Reader、协议和求解器内部头不安装。详见 [SDK 手册](../../../docs/acoustic-sdk.md)。

`AcousticClient` 拥有配置、跨调用 Reader 缓存和并发准入；`CalculationSession` 拥有稳定只读的 CalculationPlan、期限、发布、窗口、任务状态、槽位、计数与完成权。
`Calculate` 阻塞，回调在调用线程执行；同对象并发与回调重入返回 Busy，返回后无回调。失败停止新增派发，在剩余期限内收敛已知在途，不重试。

## 业务调用边界

会话消费声学模块的 `PlanCalculation`，不决定角色策略。`AcousticEnvironmentPreparer::Create(reader, environment, plan)` 借用稳定 Reader、环境选择和计划；准备对象先于计划销毁。
准备按方位惰性建立自有 `PreparedSection`，一次检查全部角色与阵元并缓存有效标量。每方位环境只准备一次，各角色同步借用编码，最后一角色编码后释放。
会话只更新当前角色源深度，用缓存合同构造预期物理结果；发送插件的参数仍是原请求与补齐默认值，避免重复规范化。

`DcpJobClient::Poll` 借用 const Job，返回完整有效快照或错误。会话先统一更新任务状态再处理结果；解析失败不半更新。结果过期与下载失败保留 Succeeded，不声称算法仍在执行。
`AcceptSectionResult` 校验任务身份和重复回执，再调用声学模块 `CheckSectionResult`；失败不占用或覆盖槽位。
`AssembleResults` 检查槽位完整性并按计划顺序调用 `ComposeSection`，不实现物理参数比较与数值平均。

## 容量与依赖

准备模块只估计单角色物理字节数；`SessionBudget.h` 集中维护六份输入、任务数加四份结果、每份 32 KiB 的现有预留。
输入检查发生在准备完成后，这些预留不是 RSS 或准备阶段分配前硬限制。
SDK 链接 preparation、contract、codec 和 HTTP，禁止本地 solver。角色、填补、观测和平均规则均在声学业务模块维护。
