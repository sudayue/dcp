# 整改后的全域 C++ 设计差异复核

> 范围说明：本报告是外部copy边界修正前的历史复核，不能代表撤回后的全量源码。当前范围见[外部副本边界修正](external-copy-boundary.md)；数学内核修改已撤回，DCP独立行为按新验证记录验收。

本轮以首审实际冻结 HEAD `7c0b94273963f69f6fabb8c9f5cfbfcda5452428` 的逐项台账为基线，重新解析整改后当前源码；没有以旧问题关闭状态代替代码审查。最终结果见 [final-coverage.json](final-coverage.json)，逐符号决策见 [final-symbol-map.jsonl](final-symbol-map.jsonl)。问题引用按最终 58 个合法 ID 校验，未知 ID 为 0。

## 范围与可追溯结果

| 对账项 | 最终结果 |
|---|---:|
| 真实解析配置 | 183，错误 0 |
| C++ 文件 | 342：341 由真实 TU/头闭包覆盖，`src/infra/log/Log.h` 仅含宏，按宏合同分类 |
| 当前符号 | 22,121，遗漏 0 |
| 当前手写符号 / GTest 生成支持 / 测试 TestBody | 13,091 / 8,113 / 917 |
| 复用原逐项合同 / 本轮逐项裁决 / 生成支持 | 12,618 / 1,390 / 8,113 |
| 稳定声明匹配 | 20,117 |
| 新增 / 移除 / 同稳定身份内容变化 | 1,882 / 1,987 / 122 |
| 自有函数、方法、构造与函数模板 | 2,610；2,555 组实际有形参声明，最大 5 参 |
| 有形参 lambda | 658 组，最大 5 参 |

183 配置包括真实编译库的 180 份配置和独立外部消费者脚本的示例及两测试共 3 份配置；外部 Global 桥只读。完整文件及 SHA 见 [final-cpp-source-manifest.jsonl](final-cpp-source-manifest.jsonl)。解析保留声明/定义位置、嵌套和局部实体、模板、别名、字段、方法及参数，不以 grep 类名代替符号清单。

初始 22,226 个符号变为 22,121 个，不能解释成删除了 1,987 个领域实体或能力。签名迁移会同时产生旧声明移除及新声明新增，测试重命名、宏展开和独立参数声明也分别计数。移除清单见 [final-removed-symbols.jsonl](final-removed-symbols.jsonl)。稳定匹配仅消除源偏移造成的假差异；保留文件/匿名命名空间/签名和无名参数的所属关系，不据此证明实现行为相等。

## 新增和改变的职责

| 领域 | 最终设计、必要性与主要反例 |
|---|---|
| 节点租约与恢复 | `NodeDirectory` 是稳定、不可复制和移动的权威代次；恢复必须完整报告并重新验证冲突，失租心跳拒绝，原槽在途信用保留到真实退出。`NodeLease` 仅可移动，释放消费凭证；已消费或已移动的凭证不能返还别人的信用。 |
| 插件实例接管 | 当前 endpoint 身份与有界退役 UUID 隔离分别维护；A→B→迟到 A 不反向接管，旧容量保到真实退出。两个 4096 上限命名并显式拒绝，Clear 不清防护；只有停止旧通信、排空并重建整个目录代次才重置。已通知移除的旧身份被接管时不重复发移除事件。 |
| 事务和提交 | `TransactionRollback` 拥有未提交事务的回滚责任，JSON 或分配异常不遗留事务。目录修改先完成可抛准备，再提交一致快照；逐分配故障测试检查索引、序号、容量和重试。 |
| 根完成与真实尾部 | Job 完成实体由正式调用链共同持有，避免 `const std::function` 的可变 target 掏空 Flight；Call 中一次通知和真实尾部资源各自表达。中间版本已被真实回归否定，最终语义见 [final-platform-job.md](final-platform-job.md)。 |
| Relay 失败与 ACK | 分类领取、政策回调、实际成功写出和 ACK 在准确锁边界维护不同事实；`Classifying` 覆盖未写出责任，只有真实 StreamWrite 成功才为 `Classified`。排空仅由真实 ACK 或首次绝对尾期完成，重复输入和迟到关闭不能抢先结束。 |
| 单声线积分 | `RayTrace` 的 7 字段为只读环境借用、4 个独立分段游标及前后边界法距；由 Init/Update/Terminate/EvaluateMedium 维护同一声线。范围从准确分段推导，删除重复缓存、thread_local 材料和未读输出。 |
| 波束与接收搜索 | `RayInfluence`、`RayContribution` 和 `ReceiverEigenSearch` 分别维护跨步波束状态、可验证的贡献公式和真实二分搜索集合；没有用参数袋替代宽签名。字段、所有权、公式和反例逐项见 [final-math.md](final-math.md)。 |
| 事件材料 | 半空间/粒度材料按当前边界类型及 long/short 选择准确分段或全局权威 HS；vacuum/rigid 不读取材料。32 组合哨值回归验证来源，避免仅靠零初始化掩盖错误来源。 |
| 独立示例 | SP15 删除 `DcpFastAcoustic` 两个未读 string 占位，7→5；声明、实现、两真实消费者及独立编译入口同步，没有增加兼容包装或修改 Global。 |

新增与改变实体逐条记入 [final-support-platform-ledger.jsonl](final-support-platform-ledger.jsonl)（106）、[final-platform-job-ledger.jsonl](final-platform-job-ledger.jsonl)（110）、[final-transport-ledger.jsonl](final-transport-ledger.jsonl)（88）、[final-math-ledger.jsonl](final-math-ledger.jsonl)（715）、[final-tests-ledger.jsonl](final-tests-ledger.jsonl)（285）、[final-example-ledger.jsonl](final-example-ledger.jsonl)（15）。每条保留自身 `decision` 和具体 `reason`，参数按用途归属 API，字段按 writer/consumer、不变量、所有权和反例判断；没有用一个泛化结论覆盖未读项。

[final-test-cases.jsonl](final-test-cases.jsonl) 记录 71 个新增或改变的测试主体及正文 SHA、具体断言语义；其他保留测试沿原消费者裁决。GTest 生成的构造、析构和注册树明确归为生成支持，手写局部结构与辅助 API 仍独立审查。最终 `ClosedExecutorWithAClassifiedFailureHasABoundedReceiptTailWithoutReclassification` 使用 Source 实际收到结果的门控，让 Relay 真实观察下游关闭；不再把物理 Cancel 当成已观察关闭。该测试 TU 的最终 SHA 为 `e76df190d30fa1b07fe16bc658a89283873191f09ea21ab3e25d4abdedbd1b38`。

## 实际验证及边界

- 数学 36 组受控输入：六类束宽 × 四种 SSP 的相干 24 组，加各束 PCHIP 非相干/半相干 12 组；整改前 P2 二进制与新 Debug 正式 local_reference 的 BTL1 逐字节一致，最大绝对误差 0。输入、二进制和输出 SHA 及真实 argv 在 `build/verification/design-remediation-2026-10-18/support-math-{before,after}/manifest.json`。这不是全部数学输入的正确性证明或性能结论。
- 数学格式 44 文件通过，19 TU clang-tidy 首轮 8 个阻断已精确修改，4 受影响 TU 及最后 bhc 复验均为 0；未关闭检查。证据为 `build/verification/fastaf-remediation/math-final-validation.json`。根端 `math-final-tests.log` 的 core/thread_pool/executor 为 3/3，最终 Debug 全量日志也记录这三个目标通过。
- 本域脚本合同 202 用例、benchmark CLI 合法与非法边界 58 检查通过，分别见 `support-script-checks.json` 与 `support-benchmark-probe.json`。Docker 成功/失败/竞争由真实 shell 和临时命令替身验证，未声称运行真实 Docker。
- SP15 使用原 UID、私有网络及清除额外 capabilities 的独立真实入口重新编译示例和两消费者：协议 9/9，combined/control_execution 各 13 场景，0 退出，25.321 秒。完整命令和日志在 `sp15-external-final.json/.log`；DCP 消费编译无诊断，Global 只读桥保留其原有两条 sign-compare 告警。
- 全仓 Debug、Release、ASan 由根端统一构建和验证。本报告的符号结论不替代根端最终测试结果；不把早期环境冲突或错误测试门控失败标成通过，也不自行运行并发 Ninja。

复现清单在 `build/verification/design-remediation-2026-10-18/final-inventory/`：复制后的 `extract_inventory.py` 从实际编译库生成 AST；`refresh_inventory.py <cpp...>` 只更新受影响配置；`compare_inventory.py` 生成稳定差异；各 `review_*.py` 仅对明确读过的实体生成具体决策，未知项失败；`check_parameter_limits.py` 核对参数；`finalize_review.py` 校验本条裁决、58 项合法引用、文件/解析覆盖和源码 SHA 后生成本报告所用 JSON。初始审查证据没有覆盖。

AST 仅覆盖当前实际配置，不能证明所有条件编译组合、任意并发调度和全部科学输入。Proto/JSON/YAML/SQL/Python 继续使用首轮逐字段台账与相应整改的真实脚本验证，不计入 C++ AST 分母。源码冻结后的 SHA 自检见 [final-support-self-check.json](final-support-self-check.json)。
