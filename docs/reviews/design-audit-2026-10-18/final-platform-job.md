# 最终差异复核：Job 与 NodeExecutionService

> 范围说明：本报告是外部copy边界修正前的历史复核，不能代表撤回后的全量源码。当前范围见[外部副本边界修正](external-copy-boundary.md)；数学内核修改已撤回，DCP独立行为按新验证记录验收。

本次只复核最终 AST 差异中的 `src/platform/job/**` 与
`src/platform/execution/NodeExecutionService.cpp/.h`，承接此前全定义审查，未把旧候选直接当作当前缺陷。
输入为 `build/verification/design-remediation-2026-10-18/final-inventory/delta-stable-platform.jsonl`。
110 个符号已逐项映射到 `final-platform-job-ledger.jsonl`，其中声明/定义的独立参数 USR 均保留；
台账每个 API 列出全部参数名、具体用途和证据，未按参数个数或 AST 重复声明推导问题。

| 裁决组 | 规则与最终实现 | 消费者及反例验证 |
|---|---|---|
| PL01 根完成与真实尾部 | Call 只有一份 `optional<const TaskDone>`；notified/forwarded 共用 Call 锁，锁外通知。根与子构造分别表达完成责任。JobService 在正式调用链中创建一个 `shared_ptr<const TaskDone>` 完成实体，根回调与 ResultWriter 共持它；不会 move 掏空根回调内部的 Flight。Call 析构先清预留/账本，再按成员逆序先释放接收工厂、后释放根完成凭证。 | TaskCoordinatorTest 的 `OwnedRootCompletionNeverCopiesItsCaptureAndRetainsItUntilTheActualTail` 验证标准/非标准复制异常捕获完全不被复制；JobServiceTest:431 保留原 20ms Stop 等待断言，逻辑超时不能让 Stop 早于实际回调尾部。取消前准备/Begin 的回归位于 TaskCoordinatorTest:415、445。 |
| PL06 发布完成一次 | PublicationCompletion 确有跨同步早拒绝、发起异常与流回调的独立责任；一个 const done 与一个 atomic 通知门闩足够，不引入结果缓存或空回调状态。Notify 借用函数并隔离全部回调异常。 | NodeExecutionClientTest:359 的早拒绝回调抛标准/非标准异常仍只通知一次；:413 的非标准结果工厂异常走真实异步流并最终排空。此异步回归不冒称覆盖不存在的同步注入点。 |
| PL07 本机准备/提交 | PrepareTask 直接返回 Task 或有限 TaskReport。Call 的 Unpublished/Prepared/Forwarded/Completed 仅表达本跳责任。所有可抛合同字段在账本发布前建立；emplace 成功后才无抛提交 Prepared 与计算信用。授权是阻塞边界，之后重核控制代次、插件 token 与收紧后的期限。 | NodeExecutionServiceTest:450 覆盖授权及前后代次端口的标准/非标准异常，拒绝后无记录/信用泄漏；:684 的重复 taskId 不完成或排空原调用；:709 缺绑定不发布半状态；:919、947 验证准备弃置和抛异常取消仍等最后句柄。 |
| PL09 Job 时间与唯一入口 | JobTable 只使用显式单调时点；CommitTerminal 统一按同代固定策略从提交 now 计算成功/失败保留到期点。BeginCompletion、CompleteJob 分别控制锁外发布前后的权利和期限复核，纯值表不持 Payload。删除墙钟、副本保留策略和旧拥有型完成/退出入口的设计保持。 | JobTableTest:148 从提交时刻起算 TTL，故意传入远期暂存 expiresAt 不能替换表策略；PublishingRetainsDeadlineAndLateSuccessCannotCommit 验证迟到成功不能越过原期限。JobService 的逻辑完成和实际执行 Drained 仍分离。 |
| PL11 精确查询与必要缓存 | QueryDelivery 只返回 optional 枚举，准确 taskId+pluginInstanceId 隔离实例；ExecutionClaimed 仍为 LocalTask 的独立授权事实，由 CaptureDeliverySnapshot 消费。Call.inputSize 是唯一输入头跨异步建流的必要本地缓存，Task::Contract 消费；没有回到 Assignment 重复声明。 | NodeExecutionRpc.cpp:239 从唯一建流附件解析后传 PrepareTask，Task::Contract 在 NodeExecutionService.cpp:1177 读取；QueryDelivery:1268 未知/旧实例正常缺失，不重投、不推导授权或退出。 |

补充核对：TaskCoordinator 的 `PrepareChildTaskRecord` 只准备正式 Task 及其资源，
通过 optional 有限失败直接返回；有界准备信用、容量等待、父取消/代次/期限复核仍保留。
`CompleteResult<TResult>` 仅在编译期区分根拥有型结果和子有限报告，共用一次完成事务；
没有通过继承/参数袋增加间接层。NodeExecutionService::Call 的五参数分别是所属 Impl、
准入 Permit、固定 Assignment、输入头长度和本地期限，均有明确消费者，保留。

此前“const 函数外壳便能保留任意 mutable 捕获”的中间方案已被真实 Debug/Release 回归否定：
JobService 原 mutable target 会把 done 移入 writer；本次最终结构改为共享同一个完成实体，
没有恢复两份 std::function 副本。const 只约束此处的拥有对象，不能被解释为禁止任意用户 target 消耗内部状态。

实际证据：`pl01-final-ownership-tests.log` 的 JobService/TaskCoordinator 两目标 2/2 通过。
最终 TaskStream 与两个相关测试 TU 已按真实 Debug compile_commands 用 g++ `-fsyntax-only` 通过，
日志 `st05-final-syntax.log`。这些证据不替代父任务在最终统一快照上的 Debug/Release/ASan 行为验收；
本报告的“已审保留”指当前设计及参数必要性的静态复核，不把审查映射数量当作整改测试完成。
