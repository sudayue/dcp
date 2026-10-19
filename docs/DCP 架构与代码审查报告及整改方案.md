# DCP 架构与代码审查报告及整改方案

## 2026-10-19 修订与实施

本节替代下文旧基线的待办、阶段安排和完成状态；下文保留为原始取证记录，不作为当前未决问题清单。
本轮经用户授权修订方案并实施，基线为 `v2.0.0` / `5aedff09`，VERSION 为 1.6.1。
开始实施时工作区只有本报告未跟踪，既有提交及工作区内容全部保留；验收后用户追加授权提交，不推送、部署或发布。

### 目标、范围与当前裁决

修复当前仍存在的声学接入、惰性结果所有权和逐跳握手期限问题，补齐正式结果接收与目录恢复回归，
同步现行文档。保持 C++17、HTTP v4、RPC v12、Model ABI、BTL1、准确实例隔离、一次执行权和真实尾部排空。

| 编号 | 实施前状态 | 本轮范围 |
|---|---|---|
| F01 | 已修复 | 保留准备直接返回失败、发布前建立合同和一次完成门闩；相关消费者回归 |
| F02 | 部分解决 | 旧拥有型完成和快捷退出入口已删除；迁移仍走 Publish 回退的生产行为测试，JobTable 保持纯值测试 |
| F03 | 部分解决 | src 地图已更新；修正根 README 的 RPC v10，核对当前直接交付链 |
| F04 | 已修复 | 保留失租拒绝续租、重登记撤销广告和完整报告冲突检查 |
| F05 | 已修复 | 保留身份隔离与旧信用分离，补明硬上限耗尽的运维代价 |
| F06 | 已修复、联合回归不足 | 补控制端已撤销实例后、同 UUID 恢复且无无关变化时重新可路由的联动回归 |
| F07 | 已修复 | 保留事务 RAII 和异常后重新提交回归 |
| F08 | 仍存在、已隔离复现 | 在现有 TL 内存接入统一解析、校验和显式设置模式；缺省等价于 Coherent |
| F09 | 仍存在 | 惰性消费后销毁正文并释放对应额度，仅保留真实回执或失败；普通集合继续保留完整结果 |
| F10 | 仍存在 | 在接入能力边界明确拒绝未完整支持的 Surface LinearLong；保留 Bottom 长格式 |
| F11 | 已修复 | 保留 TightenTaskDeadline 的单次保守换算与返回时复核 |
| F12 | 已修复 | 保留裸断流的一次分类、准确实例摘除及主动停止原因 |
| F13 | 部分解决 | Source 握手已修；补 NodeExecutionClient::OpenStream 和 NodeExecutionRpc::OpenTask 的剩余值校验与期限收紧 |
| F14 | 已修复 | 保留首次建立的有界通知尾部，不刷新原业务期限，排空仍等待真实回调 |
| C01 | 精简候选 | 保留 ResultWriter 和 Publish 回退；测试迁移不作为删线程或删存储能力的充分证据 |

**当前结果：R0–R5 均已完成。F08/F09/F10 和 F13 剩余路径已修复，F02/F06 的回归缺口及 F03 文档已收敛；
其余已修复项保持，C01 按保留裁决结束。本结论仅覆盖下述实现与验证范围，不表示全仓不存在其他缺陷。**

当前正式数据流为 HTTP 完整接收 → PreparePublicRoot → Job/任务树准入 → 本地执行或 PublishTask →
ExecuteTask 直接交付插件 → 完整输入后 ClaimExecution → 原始结果回传 → 最终预留文件 → 唯一终态提交。
旧 FetchTask/FetchTaskStream 已退役，不能继续据其设计实施整改。

### 现存问题与修订后的方案

1. **F08 / P1，声学缺省模式。** 校验缺省为 Coherent，原核仍默认 Ray，TL 读取空声场。
   复核时参考请求缩小为 3 条射线：显式 Coherent 输出 152 字节，删除 RunType 后子进程 SIGSEGV（-11）。
   在已有 FastAcousticLocal TL 接入复用 set_RunMode 显式应用有效模式；不修改通用 Ray 默认、不复制整份 DOM，
   不以尾部判空代替语义修复。覆盖缺省等价、三种 TL 模式和 Ray 拒绝；首次崩溃回归隔离进程。
2. **F09 / P2，惰性消费后正文仍占额。** std::move 绑定右值引用不保证消费者移动正文，Consumed 仍保存剩余正文，
   整窗结束前不能回收额度。现有测试额度恰好容纳整窗，不覆盖“第一份已消费、第二份才返回”。
   在现有批次/结果槽区分完整保留与消费摘要，共用派发、等待、取消；消费完成后销毁正文并同步回收额度，
   不伪造空正文成功、不用 clear 后残留 capacity 冒充内存释放。普通集合继续累计完整结果。
3. **F10 / P2，Surface 长格式未实现。** 校验接受 Geo，但 Surface 解析没有 LinearLong 分支。
   复核时两组不同 Geo 均成功且输出逐字节一致；结合实际解析可确认参数丢失，不据此量化所有工况的误差。
   入口明确拒绝 Surface LinearLong；不只补一个解析分支，也不借本次实施新增长格式数值功能。
4. **F13 / P2，中转握手遗漏。** OpenStream 只检查响应分支组合，成功时忽略剩余值（包括零）；
   OpenTask 校验剩余值但原样返回期限。复用本跳开始时刻与 TightenTaskDeadline，在成功前检查零、扩窗和到期，
   在中转专有握手确认入口安装单调收紧的合同；公开 BindContract 的精确重绑规则不变，不增加第二份有效期限缓存。
5. **F02/F06，验证收敛。** Registry 的 fsync、取消、超时测试走 ReceiveResult→Write/Finish→CompleteTask；
   JobTable 继续独立验证有限 TaskReport 与状态。目录联动测试让控制端先真实撤下 A，再恢复 A，
   无其他变化也必须恢复路由，并保留旧调用信用；不以周期全量上报掩盖漏事件。

resources/fastaf 仍为外部算法副本；本轮仅允许根 FastAcoustic.cpp 已有内存/TL 接入中的必要默认与能力拒绝，
同步维护副本修改说明，不改 src/module、src/algorithm 或科学公式，不触碰 Global 正式源码。
Postman api-engineer 的合同与验证原则用于本轮；跨进程通信是原生 brpc/protobuf，复用正式 RPC fixture，
HTTP 侧使用正式三拓扑消费者，不新增不适用的 HTTP 模拟服务或远端工作区。

### 阶段、依赖与验收

| 阶段 | 修改与依赖 | 验收 | 状态 |
|---|---|---|---|
| R0 | 固定工作区、修订本报告；后续并行工作按文件边界分工 | 已修复项不重复实施，现存缺陷有当前证据，原有改动保留 | 已完成 |
| R1 | F08/F10 的 TL 接入及核心/插件测试；独立于其他生产文件 | 缺省与显式 Coherent 相同，Ray/Surface long 明确拒绝，Bottom 与三 TL 模式不回归 | 完成 |
| R2 | F09 的现有批次及摘要所有权、消费者测试 | 一份额度的错开交付成功；只读、移动、异常、普通累计额度与真实尾部保持 | 完成 |
| R3 | F13 两层中转及握手专有收紧入口，编译全部调用者 | 较短剩余加 RTT、零、扩窗、原期限保持；公开精确重绑及单次执行不变 | 完成 |
| R4 | F02/F06 测试、F03 文档及说明收敛；与 R1–R3 分文件并行 | 正式接收器覆盖失败竞争，控制端真实恢复，文档与代码一致 | 完成 |
| R5 | 全部修改冻结后统一验证，不并发使用同一 Ninja 构建树 | Debug/Release 各 95/95，ASan/UBSan 10/10；格式/tidy、依赖及源摘要通过 | 完成 |

实现不增加依赖、通用 Manager/Adapter、透明重执行或周期重报；不重新修复 F01/F04/F05/F07/F11/F12/F14。
F05 的当前端点身份和被替换 UUID 各有 4096 条硬上限；耗尽后明确拒绝，须停止通信、排空旧调用并重建节点代次，
不能通过 TTL、旧信用归零或普通 Clear 静默遗忘隔离。F14 允许一次有界错误通知尾部，尾部不因重复停止刷新；
它不是调度/回调执行的墙钟硬上限，也不能替代真实排空。C01 维持保留裁决，不把减少类数量作为验收目标。

### 本轮执行记录

修订时已执行 WSL 的 git status --short、git rev-parse --short HEAD；基线 5aedff09，仅本报告未跟踪。
本轮未推送、部署或修改 Global；提交已获用户后续授权。以下均为本轮实际结果，不复用前次复核的八项目标。

实现与消费者维护入口：

- [FastAcoustic.cpp](../resources/fastaf/FastAcoustic.cpp)：校验输出有效 Run_Mode，同次调用显式应用；Surface long 早拒绝且失败不改结果。
  根接入之外的外部 src/include 无差异，副本 README 的修改清单已同步。
- [WorkflowRuntime.cpp](../src/plugins/framework/execution/WorkflowRuntime.cpp)：现有 CallBatch 的完整结果/摘要保留策略，
  消费前保存真实回执，正文析构后再扣账；普通集合、文件读取和取消尾部复用原路径。作者接口不变。
- [NodeExecutionClient.cpp](../src/platform/job/NodeExecutionClient.cpp)、
  [NodeExecutionRpc.cpp](../src/platform/execution/NodeExecutionRpc.cpp)、
  [TaskStream.cpp](../src/transport/TaskStream.cpp)：两层中转校验实际发出窗口并换算期限，
  BindHandshakeContract 仅允许握手阶段收紧；身份、编码、容量及普通精确重绑保持。
- JobRegistry 测试通过正式预留接收器验收 Running 期间的 Finish、取消/超时和最终提交复核；
  两项明确的 Fallback 测试保留。NodeSession 联合回归验证控制端撤销、同 UUID 恢复、无无关通知重报及旧信用保留。
- 根 README、平台/通信/插件说明、architecture/reference 和本报告同步；旧 Fetch 主链仅保留历史含义。

证据目录为 `build/verification/report-remediation-2026-10-19/`，聚合入口为 `final-validation.json`。
每条正式命令、消费者选择、退出码和源码摘要均在 JSON 中保存。

| 实际范围 | 本轮结果 | 证据 |
|---|---|---|
| 声学新增回归链接旧接入、Workflow 新回归运行旧实现、两中转回归链接保存的旧库 | 声学 2 项失败（缺省子进程 SIGSEGV）；Workflow 只读/消费异常失败而移动通过；两中转真实期限遗漏失败 | acoustic-red-final.json、workflow-red.json、relay-red.json、relay-red-final.json |
| `DCP_BUILD_JOBS=4 ./scripts/build.sh debug` 与 release | 两配置正式生产构建通过；最终消费者构建各 78 个目标通过 | debug-production-build.json、debug-final.json、release-final.json |
| `python3 scripts/run_tests.py debug --suite contracts --suite infra --suite transport --suite platform --suite plugin_framework --suite model --suite fast_acoustic -- --parallel 1` | 完整所选 95/95，155.14 秒 | debug-selection.json、debug-final-tests.log、debug-final.json |
| 上述命令改用 release | 完整所选 95/95，141.54 秒 | release-selection.json、release-final-tests.log、release-final.json |
| 既有独立 ASan/UBSan 树构建并运行十个风险目标，精确 CTest 正则、parallel 1 | 整体 10/10，32.01 秒；泄漏检查开启，源码无漂移 | asan-final.json、asan-final-build.log、asan-final-tests.log |
| `python3 scripts/verify.py format` 显式选择 DCP 文件，外部根接入单独 clang-format-18；git diff --check | 17 份修改的 C++ 文件通过；无全仓重排 | format-selection.json、format-final.json、format-final.log |
| `python3 scripts/verify.py tidy --mode debug` 显式选择四个生产单元；外部根接入单独按真实 GCC 位置分析 | LLVM18 无阻断，既有命名/复杂度等提示保留 | tidy.json/.log、acoustic-entry-tidy-final.json/.log |
| `python3 scripts/ci/check-target-dependencies.py --build-dir build/debug` 与 release | 生产禁链、实际头依赖、测试链接及动态库守卫通过 | dependency-guards.json、两个 dependency-guard.log |

两配置 95 项包含正式 Model、平台生命周期、根/子调用、取消、结果确认、真实退出及声学 HTTP 的
combined/control_execution/multi_node；不是全仓 112 项验收。网络测试运行于独立用户/网络命名空间，
映射原 UID/GID 并撤销额外能力，不占用或停止用户现有服务。
ASan 环境为 `detect_leaks=1:halt_on_error=1:strict_string_checks=1`，UBSan 为
`halt_on_error=1:print_stacktrace=1`，仅沿用既有 `test/sanitizers/BrpcLeak.supp`，Conan 依赖未重新插桩。

首轮中转绿测为 2/3：新表错误期待原始 TransportFailure，正式分类已有策略返回 Unavailable；
仅修正测试期望并补准确实例摘除/健康实例保留断言，未改变生产错误映射。完整最终两配置均重新执行 95 项。
声学独立 tidy 首次因 LLVM 默认探测到错误的 GCC 标准库而失败；按仓库 compiler_arguments 取得实际 GCC 路径后通过，
未关闭检查。原失败日志保留，不能当作通过。红测仅使用验证目录中的独立对象和库，没有回退当前源码或替换正常构建产物。

未覆盖全套脚本/安装包、全仓 TSan、aarch64 实机、跨机生产负载和全部科学输入。
F09 新增四场景使用小内存正文，惰性大文件没有单独新增回归；已有文件消费者回归及物化/释放静态链核对保留。
C01 不删除线程或 Publish 回退；现有必要尾部仍按本轮生命周期测试验收。本轮范围内无剩余实施项。

## 原基线审查记录（历史）

以下内容记录 408a6242 的原判断和当时建议；其中“当前”“未实施”“问题存在”等用语均指原审查时点。

### Context

用户要求审查当前 DCP 的模块职责、数据结构与数据流、开发者可读性和可维护性、功能缺陷，以及过度防御、过度拆分和无意义封装/代理/等待。本次交付为问题报告和可执行整改方案，不实施代码修改。

审查基线：分支 `v2.0.0`，HEAD `408a6242`；[VERSION](file:///home/ss/workspace/dcp/VERSION) 为 `1.6.1`，当前正式合同为 HTTP v4 / RPC v12。工作区已有 [ExecutionCall.h](file:///home/ss/workspace/dcp/src/contracts/ExecutionCall.h) 构造函数格式改动，完整保留，不作为本次整改对象。

### 范围与证据规则

- 以当前生产代码、接口、调用者和测试源码为依据；历史整改文档不作为当前完成证据。
- 追踪 HTTP→Job/任务树→本机/远端执行→插件→结果及真实退出，同时审查存储与目录生命周期。
- 区分静态确认的问题、需要运行复现的风险、维护性建议和未覆盖项。
- 不以文件长度、类数量、存在 PImpl、转发或重复检查本身认定问题。
- 保留 C++17、HTTP v4/RPC v12、Model ABI、BTL1、准确实例隔离、无透明重执行和有界资源合同。
- 本轮仅只读取证；未执行构建、测试、Sanitizer、部署或提交，不宣称运行验证通过。

## 结论与优先级

主边界总体合理：Platform 与插件进程隔离；业务值、状态服务、协议适配和 application 装配分开；目录是调度权威，数据库只是投影；正文所有权与执行事实、业务终态、真实资源退出分别表达。推荐局部修复与边界收敛，不做全仓重写或继续增加通用框架。

本次共记录 **14 项：6 项 P1、7 项 P2 确认问题、1 项 P2 异常路径风险**，另列 1 个尚不能直接删除的精简候选。这里的“确认”指静态代码和可达调用链确认，不代表已运行复现。P1 应优先修复并阻止带病发布；P2 纳入后续完整行为整改。编号用于追踪，不表示严重度顺序。

| 顺序 | 编号 | 等级 | 问题及主要影响 |
|---|---|---|---|
| 1 | F01 | P1 | 子任务准备与取消数据竞争，可能触发未定义行为 |
| 2 | F08 | P1 | 缺省 RunType 校验与执行错配，TL 读取可能解引用空指针 |
| 3 | F04 | P1 | 失租节点直接续租，绕过当前在线发布冲突规则 |
| 4 | F05 | P1 | 已被替换的旧插件 UUID 迟到登记，可反向替换新实例 |
| 5 | F11 | P1 | 授权响应重复扣减往返耗时，有效调用提前超时 |
| 6 | F12 | P1 | 裸断流遗漏失败分类，故障插件未按政策及时摘除 |
| 7 | F10 | P2 | Surface LinearLong 被接受但 Geo 参数未进入计算 |
| 8 | F09 | P2 | 惰性消费后仍保留正文，后续结果可能被额度误拒 |
| 9 | F13 | P2 | 已绑定握手不采用更短期限，通信资源超时收敛延后 |
| 10 | F14 | P2 | 中转主动关闭依赖对端响应或原业务期限，影响排空 |
| 11 | F06 | P2 | 幂等恢复遗漏可见集合变化通知，控制端持续漏实例 |
| 12 | F02 | P2 | 测试消费旧完成/退出入口，生产路径证据与接口维护分叉 |
| 13 | F03 | P2 | 当前开发入口保留旧协议和旧模块地图，误导维护 |
| 14 | F07 | P2／条件风险 | C++ 异常后投影事务可能残留，未证实常规输入稳定触发 |

四个审查重点的对应判断：模块边界无需推倒重建；数据结构应重点分开“同步准备结果/异步完成”“登记幂等/在线变化”“失租/被替换”“结果正文/已消费摘要”；可读性收益首先来自规则和入口收敛，而不是缩短函数；已发现的多余等待集中在主动关闭语义，不应扩展为删除真实资源尾部等待。

### 当前主数据流

```text
HTTP 完整接收原始正文
  → PreparePublicRoot 冻结发布、操作和预算
  → JobRegistry 预留最终结果空间
  → TaskCoordinator 接纳根树 → JobExecutor 有界派发
  → 准确节点/插件实例预留及任务绑定
  → combined 本地发布 / control 经 PublishTask 发布
  → 插件 FetchTask + FetchTaskStream 完整接收 → ClaimExecution
  → PluginRuntime → Compute / Workflow
  → 原始结果沿任务流返回 → 根结果接收器写入最终预留文件
  → JobRegistry 唯一终态提交 → HTTP 等待者获取读取租约并发送
```

子任务通过父 Workflow 的调用端口进入同一协调器，复用冻结发布和父期限，结果沿原链返回父插件。取消、结果交付确认、真实执行退出和通信尾部是独立控制事件，不把任一事件冒充全部完成。

### 数据与状态责任判断

| 概念 | 当前责任 | 审查判断 |
|---|---|---|
| 发布、操作、实例广告 | contracts 的业务值 | 合理；发布身份与进程实例身份应继续区分 |
| Job 状态、结果元数据、TTL | JobTable / JobRegistry | 分工合理；旧完成入口应收敛，真实存储与终态提交顺序需保持 |
| 冻结发布、父子关系、作用域 | TaskTree | 纯值规则，不引入锁和 RPC |
| 绑定目的地、预留、控制侧信用 | TaskCoordinator | 责任合理；准备结果与异步完成混用是具体问题 |
| 本机投递、一次授权、结果确认 | NodeExecutionService | 与控制树及插件执行账本承诺不同，不能简单合并计数 |
| 准入、activity、执行退出 | 插件运行时的各自账本 | 真实占用与通知分离有必要，不能以“状态多”整体删除 |
| 正文、文件事务、读取权 | Payload / FileStore | 资源所有权有明确边界；不是无意义封装 |
| 目录与运维数据 | 实时目录 / 非权威投影 | 必须保持单向依赖，不能用数据库代替实时调度事实 |

### 不建议删除的机制

- 同步完成与异步完成都可能发生，完成捕获副本、共享租约和真实尾部保活有具体用途。
- 目录选择后、阻塞操作后、重新取得锁后复核实例、期限和取消，是上下文变化后的复核，不是同一条件无意义重检。
- Returned、Drained、业务终态、结果确认和通信关闭不能压成一个布尔值。
- 现有信用等待仅在已返回任务收尾时按原期限发生；没有证据支持直接去掉等待或提前归还信用。
- 协议适配、远端代理和 application 接线不以“只有转发”判定冗余；应看是否承担信任边界、来源校验、所有权或真实部署差异。

## 问题证据与最小整改

### F01 / P1：子任务发布后的准备尾部与取消路径存在数据竞争

证据：[TaskCoordinator.cpp:1135–1149](file:///home/ss/workspace/dcp/src/platform/job/TaskCoordinator.cpp#L1135)。准备函数以共享 `optional<TaskReport>` 和完成回调传回同步结果；`BindCall` 已把 Call 发布至 destinations，释放账本锁后，准备函数仍读取失败槽并无锁替换 `done`。

并发取消从 [TaskCoordinator.cpp:741–755](file:///home/ss/workspace/dcp/src/platform/job/TaskCoordinator.cpp#L741) 取得同一个 Call，通过 `CompleteResult` 在 Call 锁内移动 `done`，随后锁外执行回调。准备尾部未取得该锁，存在两组独立竞争：同一个 `std::function` 的移动/替换，以及共享 optional 的 emplace/读取。正式准备/取消 RPC 可并行，取消无需知道尚未返回的子 taskId。

影响：正常取消、超时扫描即可触发 C++ 未定义行为；不能因为共享指针保活或存在其他互斥锁而认为安全。证据等级为静态确认并经独立反证，尚无本轮运行复现。`ownsCall` 在发布锁内建立且之后不再修改，不属于该问题；`completionLifetime` 也未确认独立竞争。

最小整改：内部准备函数直接返回失败值，最终完成回调在绑定可见前安装；删除共享失败槽和尾部回调换装。保留取消门闩、一次转发、根调用捕获保活和双尾部释放规则。测试固定“绑定发布后、准备返回前”的取消窗口，覆盖 CancelRoot/CancelChild 与 Begin 的先后关系；资源最终回到基线。TSan 用于检查冲突访问，但需注明 bthread/brpc 和未插桩依赖的局限。

### F02 / P2：部分测试通过旧生产入口绕过当前结果/退出主路径

[JobRegistry.cpp:108](file:///home/ss/workspace/dcp/src/platform/job/JobRegistry.cpp#L108) 与 [JobTable.cpp:155](file:///home/ss/workspace/dcp/src/platform/job/JobTable.cpp#L155) 的 `CompleteJob(ExecutionOutcome)` 在当前生产树无调用者，测试仍大量使用；[TaskCoordinator.cpp:566](file:///home/ss/workspace/dcp/src/platform/job/TaskCoordinator.cpp#L566) 的 `ReportExecutionExited(taskId)` 同样仅由测试消费，另行维护一套无需报告来源的退出入口。

理解成本：开发者需要维护新旧两套完成入口，部分 fsync/Publishing 测试覆盖的是旧的“结果返回后再发布”顺序，而生产根流已直接写入最终预留文件；快捷退出入口也不覆盖正式来源校验。

最小整改：将测试迁移至 `ReceiveResult → Write/Finish → CompleteTask` 和准确来源的 `ReportExecutionState`，再删除仅供测试的生产入口。复用 [JobRegistryTest.cpp:371](file:///home/ss/workspace/dcp/test/platform/job/unit/JobRegistryTest.cpp#L371) 的正式结果接收方式。保留 FileStore 自身 Publish 能力，不借此全局删除 ExecutionOutcome。

### F03 / P2：现行开发入口的协议与模块地图已失真

[README.md:11](file:///home/ss/workspace/dcp/README.md#L11) 仍写 RPC v10；[src/README.md:8–18](file:///home/ss/workspace/dcp/src/README.md#L8) 仍把已退出生产的 modules/environment、modules/acoustic、旧声学 Proto 和插件路径作为现行设计。当前 [架构说明:5](file:///home/ss/workspace/dcp/docs/architecture.md#L5) 与 [构建职责清单:1](file:///home/ss/workspace/dcp/cmake/DcpModules.cmake#L1) 已指向 RPC v12 和 FastAcoustic。

影响：新增参数、定位业务归属、编写消费者时会从错误入口开始，增加维护成本和误改概率。整改仅校正现行入口与引用，历史归档保留历史含义；协作规则文件的同步另行确认，不在本次实现授权内。

### F04 / P1：节点失租后直接续租，可恢复与当前在线集合冲突的发布

证据：[NodeDirectory.cpp:82–115](file:///home/ss/workspace/dcp/src/platform/node/NodeDirectory.cpp#L82) 的同 UUID 登记与心跳直接刷新时间；[NodeDirectory.cpp:174–190](file:///home/ss/workspace/dcp/src/platform/node/NodeDirectory.cpp#L174) 在接收发布时跳过已过期节点。

最短时序：A 过期但未清扫 → B 发布同插件/同语义版本但不同操作合同，被接受 → A 心跳或同 UUID 登记恢复 → A 的旧路由重新生效而未复核冲突。NodeSession 在心跳成功且广告未变脏时不重报，冲突可持续存在。不同发布文本但语义版本相等的情况同样需要覆盖。

整改：已失租心跳拒绝；恢复登记先撤销旧报告的可调度性，复用原节点/插件容量槽，只有新的完整报告经过既有合同冲突检查后才能恢复路由。不得通过清空在途计数获得新信用。用受控时钟覆盖心跳、重登记、冲突与无冲突恢复，以及已有预留的迟到释放。

### F05 / P1：已被新插件实例替换的旧 UUID，可通过迟到原样登记反向替换新实例

证据：[PluginCatalog.cpp:77–106](file:///home/ss/workspace/dcp/src/platform/execution/PluginCatalog.cpp#L77)、[PluginCatalog.cpp:133–147](file:///home/ss/workspace/dcp/src/platform/execution/PluginCatalog.cpp#L133)。A 在线时 B 在同端点替换 A；A 从活动表删除，退役表仅在有在途调用时保留容量。A 原样登记迟到后，不再命中“仍在活动表的过期实例”保护；冻结信息相同也不会触发退役表的冲突，B 反而成为新的替换对象。

影响：旧登记可把路由切回旧 UUID，使指向真实新进程的任务被实例校验拒绝并诱发反复登记。这里确认的是目录可用性/代次隔离缺陷，不声称执行阶段 UUID 校验也被绕过。

整改：区分“失租可恢复”和“已被新代替换不可恢复”，退役身份保护与在途容量记录分离；不能在最后一次旧调用释放时一起忘掉替换事实。保持现有协议和无反向 Probe。禁止恢复记录使用目录内部有界策略，不新增部署或 RPC 字段；容量耗尽时明确拒绝会丢失隔离事实的新替换，不能静默淘汰旧记录。记录不随 Expire、Release 或普通 Clear 提前删除，只随目录对象所属代次销毁回收；不承诺跨平台重启的无限历史隔离。测试覆盖 A→B→原样 A、有/无在途、旧释放后迟到登记及隔离记录容量边界。该状态用于真实代次隔离，不与容量计数合并。

### F06 / P2：登记“幂等”掩盖在线可见集合变化，导致控制端漏实例

证据：[PluginCatalog.cpp:88–90](file:///home/ss/workspace/dcp/src/platform/execution/PluginCatalog.cpp#L88) 将未清扫过期实例恢复归为 `kIdempotent`；[PluginService.cpp:97–104](file:///home/ss/workspace/dcp/src/platform/execution/PluginService.cpp#L97) 仅在 IsChanged 时通知；[NodeSession.cpp:141–173](file:///home/ss/workspace/dcp/src/platform/node/NodeSession.cpp#L141) 只在 dirty 时生成并比较完整报告。

时序：A 过期未清扫 → 其他插件变化触发不含 A 的快照并上报 → A 原样恢复但无变化通知 → 本机可用、控制端仍无 A，直到另一项无关变化发生。问题不是报告去重本身，而是把“冻结登记不变”和“可调度集合没变化”混为同一事实。

整改：登记结果独立表达可见集合是否变化，过期恢复保持幂等登记语义但必须通知；不增加周期全量上报来掩盖漏事件。测试先观察控制端撤销 A，再恢复 A，要求无其他变化也能恢复路由，并验证旧容量未丢失。

### F07 / P2（异常路径风险）：投影事务内 C++ 异常缺少回滚，后续重试可能无法恢复

证据：[RuntimeDb.cpp:394–440](file:///home/ss/workspace/dcp/src/platform/projection/RuntimeDb.cpp#L394) 开始事务后，只在显式 SQL 失败分支调用 Rollback；[RuntimeDb.cpp:352–371](file:///home/ss/workspace/dcp/src/platform/projection/RuntimeDb.cpp#L352) 在事务中构造和序列化 JSON；[NodeProjection.cpp:75–89](file:///home/ss/workspace/dcp/src/platform/projection/NodeProjection.cpp#L75) 捕获异常并重试，但没有终止原事务。

若事务中的 C++ 操作抛异常，下一轮 BEGIN 可能持续报“事务已存在”。异常安全缺口可以静态确认，但本轮未证明合法常规广告能稳定触发此异常，不能描述为普通请求必现问题。

整改：在现有 RuntimeDb 内使用局部事务 RAII，所有未提交退出都回滚，避免扩大成通用数据库框架。注入一次事务内异常，随后对账有效快照，验证连接可恢复且外部只能看到完整旧/新快照。

### F08 / P1：RunType 缺省校验与原核默认不一致，声场读取可能解引用空指针

[FastAcoustic.cpp:189](file:///home/ss/workspace/dcp/resources/fastaf/FastAcoustic.cpp#L189) 将缺省 RunType 按 Coherent 校验，但 [FastAcoustic.cpp:481–484](file:///home/ss/workspace/dcp/resources/fastaf/FastAcoustic.cpp#L481) 直接把原 JSON 交给原核，未应用该默认值。[json_in_out.cpp:915](file:///home/ss/workspace/dcp/resources/fastaf/src/module/json_in_out.cpp#L915) 只在字段存在时设置模式。

原核 Beam 值初始化后枚举零值为 Ray，默认设置没有覆盖它；证据为 [bhc_interface.cpp:353–379](file:///home/ss/workspace/dcp/resources/fastaf/src/module/bhc_interface.cpp#L353)、[bhc_params.h:193](file:///home/ss/workspace/dcp/resources/fastaf/include/bhc_params.h#L193)、[input_Beam.hpp:9–33](file:///home/ss/workspace/dcp/resources/fastaf/src/module/input_Beam.hpp#L9)。Ray 分支不分配 TL 声场，而 [FastAcoustic.cpp:522](file:///home/ss/workspace/dcp/resources/fastaf/FastAcoustic.cpp#L522) 随后直接索引初始为空的 u_AllSources。

触发：有效请求省略 RunType，Ray 运行正常返回且未被取消或超时拦截。结果不是正确应用默认 Coherent，而是可能使插件进程崩溃。可由 [参考请求](file:///home/ss/workspace/dcp/test/FastAcoustic/reference/Request.json) 删除 RunType、缩小 NumRays 构造；本轮未实际运行该用例。

整改：在 FastAcoustic 业务入口统一解析、验证并显式应用 TL 模式，复用原核 set_RunMode，不修改通用原核的 Ray 默认，不复制整份 JSON，也不用事后空指针检查掩盖模式错配。补缺省与显式 Coherent 等价、显式 Ray 拒绝、三种 TL 模式不变的回归；首次复现放在隔离子进程，避免带崩整套测试。

### F09 / P2：惰性结果消费后仍保留正文，后续结果被额度误拒

[WorkflowContext.cpp:96–111](file:///home/ss/workspace/dcp/src/plugins/framework/execution/WorkflowContext.cpp#L96) 使用 std::move(outcome) 调用右值引用消费者；这只是绑定引用，不保证消费者移动或释放正文。[WorkflowRuntime.cpp:164–177](file:///home/ss/workspace/dcp/src/plugins/framework/execution/WorkflowRuntime.cpp#L164) 随后把残留完整结果存入槽位并继续计入额度；[WorkflowRuntime.cpp:737–758](file:///home/ss/workspace/dcp/src/plugins/framework/execution/WorkflowRuntime.cpp#L737) 要等整窗返回才转为摘要。

触发：窗口为 2，结果额度只够 1 份；第一份先返回并被合法的只读消费者解析，父会话恢复等待，第二份再返回时仍看到第一份占额，因而失败。已有 [WorkflowRuntimeTest.cpp:468](file:///home/ss/workspace/dcp/test/plugins/framework/unit/WorkflowRuntimeTest.cpp#L468) 也使用只读消费者，但额度足够整窗，未覆盖此时序。

整改：让现有 CallBatch/Replies 区分“保留完整结果”与“已消费摘要”；惰性路径消费完成后只保留真实回执/失败并销毁正文，普通集合继续累计持有完整结果。复用原派发、等待和取消循环，不再建一套执行器，也不制造空正文成功结果。不能仅 clear 字符串却留下 capacity，再宣称内存已归还。测试覆盖错开交付、只读消费、主动移动、消费异常与普通集合的累计额度。

### F10 / P2：Surface LinearLong 被校验接受，但 Geo 参数被静默丢弃

[FastAcoustic.cpp:155–165](file:///home/ss/workspace/dcp/resources/fastaf/FastAcoustic.cpp#L155) 和 [FastAcoustic.cpp:301–309](file:///home/ss/workspace/dcp/resources/fastaf/FastAcoustic.cpp#L301) 对 Surface/Bottom 共用校验，均接受 LinearLong 并验证 Geo；[json_in_out.cpp:622–643](file:///home/ss/workspace/dcp/resources/fastaf/src/module/json_in_out.cpp#L622) 的 Surface 解析却没有长格式分支，落到 MODE_NONE，不读取 Geo。Bottom 在同文件 692–710 行有对应分支。

触发：Surface 为 halfspace，至少两个 Shape 点，LinearLong 与匹配的分段 Geo。请求被接纳，但计算没有使用所指定的分段材料参数；不是整个 Surface 或 Shape 被忽略。参数丢失静态成立，具体 TL 误差大小未做数值测量。

推荐本轮最小整改：入口明确拒绝尚未完整支持的 Surface LinearLong，保留 Bottom LinearLong。这会把原来的静默成功改为明确参数错误，必须同步能力说明。不能只给解析器补枚举分支：现成 [input_boundary.hpp:242–260](file:///home/ss/workspace/dcp/resources/fastaf/src/module/input_boundary.hpp#L242) 的 Surface HS 设置还涉及复声速和保护点材料完整性。完整支持属于后续独立数值功能，不混入本次缺陷修复；验收明确拒绝、Bottom 长格式和既有 Surface 三种格式不回归。

### F11 / P1：绑定确认及执行权响应重复扣除本跳耗时

[TaskInvocationClient.cpp:575–582](file:///home/ss/workspace/dcp/src/transport/TaskInvocationClient.cpp#L575) 和 [TaskInvocationClient.cpp:655–663](file:///home/ss/workspace/dcp/src/transport/TaskInvocationClient.cpp#L655) 使用 startedAt + allowed - elapsed 更新期限。startedAt 锚点已经保守扣除了一次 RPC 往返，再减 elapsed 属于二次扣减。

例：往返耗时 600ms、对端返回剩余 1000ms，保守扣一次后应还剩 400ms；当前期限落在发起后 400ms，回包时已经过期。ClaimExecution 会误判超时，ConfirmTaskBinding 还可能返回成功却交出已到期的 deadline。同文件 [488–494 行](file:///home/ss/workspace/dcp/src/transport/TaskInvocationClient.cpp#L488) 的子流握手已有正确的保守换算可复用。

整改：统一使用 min(originalDeadline, startedAt + allowed)，更新后检查当前时间。保留原绝对期限、不刷新窗口、不重新领取执行权、不透明重试。复用 [TaskRpcBindingTest.cpp:307](file:///home/ss/workspace/dcp/test/platform/node/integration/TaskRpcBindingTest.cpp#L307) 的真实 RPC fixture，补“返回剩余的一半 < RTT < 返回剩余”的受控响应、零剩余和原期限更短三个边界。算术确认，运行时序待回归。

### F12 / P1：裸断流跳过失败分类，遗漏准确实例摘除

[TaskStream.cpp:1212–1238](file:///home/ss/workspace/dcp/src/transport/TaskStream.cpp#L1212) 的 on_closed 领取完成权后直接交付失败，未执行普通 Fail 路径的 classifyFailure。[NodeExecutionRpc.cpp:370–385](file:///home/ss/workspace/dcp/src/platform/execution/NodeExecutionRpc.cpp#L370) 为正式本地来源安装了分类政策，但 complete 回调不补偿；[NodeExecutionService.cpp:1252–1269](file:///home/ss/workspace/dcp/src/platform/execution/NodeExecutionService.cpp#L1252) 的分类实际负责摘除准确插件实例并转换为 Unavailable。

触发：输入已接纳后，对端直接断流，关闭回调先赢得完成权。故障实例未按本路径及时摘除，仍可能被选中，直接来源与中转失败政策也不一致。其他心跳机制未来可能收敛，不等于此处已履行失败政策。

整改：基于 on_closed 已捕获的回调快照，在锁外分类并完成一次；不能在状态已关闭后再调用 Fail 争抢完成权，也不能重新读取已经移走的 roles。异常边界沿用现有分类政策。区分本地主动停止与远端异常，避免补修后误摘健康实例。裸断流回归应验证分类/完成各一次、无 resultReceived、准确旧 UUID 被摘除而同端点新 UUID 不受影响。

### F13 / P2：已绑定握手验证更短剩余期限，却没有采用

[TaskStream.cpp:1456–1485](file:///home/ss/workspace/dcp/src/transport/TaskStream.cpp#L1456) 校验 BoundTaskResponse.remaining_timeout 后，只有 selected 子调用分支收紧 deadline；已绑定调用继续沿用旧期限。正常生产节点调用会走该分支。

影响：对端返回更短期限后，来源可能继续按旧期限发送、等待或接收，多占通信和接收资源。外层执行授权仍有校验，因此不声称算法获得了更长执行权。

整改：在专有握手确认入口单调收紧会话有效期限，统一绑定和子调用的本跳换算，不额外缓存另一份可漂移的有效期限。保留公开 BindContract 的精确重绑规则；[TaskStreamTest.cpp:494–528](file:///home/ss/workspace/dcp/test/transport/integration/TaskStreamTest.cpp#L494) 已明确要求包括 deadline 在内完全匹配。补较短期限加 RTT、到期前后、零值、扩大期限拒绝及公开重绑不变的测试。

### F14 / P2：中转主动关闭仍可能依赖对端响应或原业务期限

[TaskStream.cpp:2422–2435](file:///home/ss/workspace/dcp/src/transport/TaskStream.cpp#L2422) 的 TaskRelay::Close 调用普通 Fail；[TaskStream.cpp:2206–2251](file:///home/ss/workspace/dcp/src/transport/TaskStream.cpp#L2206) 在正文转发后若成功发送失败帧，就进入 RejectHandshake，仅关下游、保留上游；空闲处理到原业务期限才再次收口。

触发：长任务、上游保持连接但不处理失败帧、本地主动关闭只调用一次。会话和捕获可能一直保留，WaitDrained 不及时完成。这不是等待正在运行的回调，而是把普通失败交付的等待策略用于主动停止。正常上游配合关闭或第二次 Close 会掩盖问题。

整改：将本地主动停止与普通失败交付分开，前者尽力通知后关闭两端，不等待原业务期限，不通过伪造 Drained 清账。复用现有 Close、Report 一次完成门闩和真实尾部计数，停止原因不能被解释为远端故障摘除。回归使用长业务期限与沉默上游，单次 Close 后有界收敛；再阻塞真实回调，确保不会提前宣告排空。保留握手拒绝时必须先交付具体错误的正常路径。

## 精简与可读性整改边界

### C01：ResultWriter 和二次 Publish 回退需先证明职责，再决定去留

[JobService.cpp:23](file:///home/ss/workspace/dcp/src/platform/job/JobService.cpp#L23) 的 ResultWriter 对已写最终文件的成功结果仍做队列/线程中转；[JobRegistry.cpp:178](file:///home/ss/workspace/dcp/src/platform/job/JobRegistry.cpp#L178) 保留非本 Store 正文的 Publish 回退。这是精简候选，不计作已确认 bug。

先完成 F02，建立所有正式成功结果经过预留接收器的证据，再删除不再被生产需要的回退。不能直接删除线程：终态失败、取消竞争、最后引用析构可能仍触发文件清理；[JobExecutor.cpp:51](file:///home/ss/workspace/dcp/src/platform/job/JobExecutor.cpp#L51) 的 Flight 捕获释放也参与 Stop 排空。必须证明清理 I/O 的位置和完成回调重入安全，才可改为直接提交；如果线程仍承担必要隔离，保留并写清这一职责，不能宣称它是完整 I/O 隔离层。

### 具体收敛原则

- F01 用返回值表达同步准备失败，异步回调只承担异步完成，避免共享临时槽和回调换装。
- F04/F05/F06 让目录自身维护在线/失租/被替换与容量规则，外围服务只消费明确结果，不在多层拼接状态更新。
- F08/F10 保证校验认可的语义就是求解器实际执行的语义；不在每层重复建立不同默认值。
- F09 让正文所有权与摘要状态一致，不能要求业务作者了解内部 std::move 和额度记账细节。
- F11–F14 收敛期限换算、失败分类和关闭政策，复用现有对象及完成权，不新建通用 Manager/Adapter/Deadline 框架。
- 不按长度拆 TaskCoordinator、TaskStream 或 WorkflowRuntime；优先在其现有职责内用私有方法组织同一规则。只修改涉及行为的注释、日志和接口说明，不顺带重命名全仓。

## 原分阶段实施方案（历史，不作为本轮待办）

下列是后续实施方案，本次尚未执行。各阶段均包含实现、必要调用者、回归及现行文档同步；不得只更新声明或以测试快捷入口验收生产行为。

### S0：固定基线与补充回归入口

- 开始实施时重新检查工作区；保留用户已有 ExecutionCall.h 修改，只处理本报告涉及行为。
- 复用现有 TaskCoordinator、目录、TaskRpcBinding、TaskStream、WorkflowRuntime、FastAcoustic、RuntimeDb 测试 fixture。先建立可失败回归，再做对应修复，不以宽泛 stress 或增加 sleep 代替确定时序。
- 模式崩溃用隔离进程；值目录用显式时间点；并发用门闩安排危险窗口。检查事件因果，不能为了稳定测试反而给原本竞争的两次访问增加 happens-before。
- 最小验证基线为相关测试真实通过；测试环境无法配置时记录阻塞，不得引用历史通过记录代替。

### S1：修复 P1，按三个独立行为组验收

1. **任务准备与授权：F01、F11。** 修改 TaskCoordinator 的内部准备返回类型及实现、TaskInvocationClient 的两处期限计算，同步相应测试。子 Call 在发布前安装最终非空完成动作，保留 notified/Begin 的门闩语义；不可简单设空回调。验证 CancelRoot/CancelChild、超时、一次授权、准确失败事实和两类资源尾部。
2. **目录恢复与代次：F04、F05，并一并修复同边界 F06。** 修改 NodeDirectory、PluginCatalog 的状态及登记结果，更新 PluginService 消费变化通知；NodeSession 复用已有拒绝后重登记和完整上报流程。不得清空在途信用或用周期重报掩盖漏事件。
3. **声学默认与流故障：F08、F12。** FastAcoustic 显式应用有效模式；TaskStream 裸断流按一次完成权调用准确实例分类。分别验收数值默认等价及本地/远端故障收敛。

同组可能修改同一文件，必须串行整合；不把多个执行者同时放到 TaskStream 或目录实现上。

### S2：收敛资源与关闭行为

- **F13、F14：** 在 S1 流失败政策基础上统一握手期限与主动停止。覆盖 bound/child、source/relay、握手拒绝/运行断流/本地主动停机，维护真实尾部计数。
- **F09：** lazy 消费后销毁正文，仅保留摘要；保持普通集合、StopPending、取消和父 activity 的恢复规则。
- **F10：** 显式拒绝未完成的 Surface LinearLong，并同步正式输入能力说明，不借此开展通用数值原核重构。
- **F07：** RuntimeDb 局部事务 RAII，异常恢复后可再次完整对账；投影异常仍不得影响调度权威或变成调度回退数据源。

### S3：迁移测试、退役旧入口、改善开发入口

- **F02：** JobRegistry/JobTable 测试改走 ReceiveResult→Finish→CompleteTask；TaskCoordinator 测试用准确来源的 ReportExecutionState。复用现有接收器 fixture，集中调整测试辅助构造，不为测试保留另一条生产完成路径。
- 删除确认仅测试使用的 CompleteJob(ExecutionOutcome) 和 ReportExecutionExited；同步声明、实现和全部调用者。ExecutionOutcome 在插件作者接口仍有业务用途，不能全局删除。
- **C01：** 测试迁移后才裁决二次 Publish 回退，再评估 ResultWriter；没有阻塞和尾部证据就保留，不为了“减少一个类”提前移除。
- **F03：** 更新现有根 README、src README 及相关现行架构/参考，纠正 RPC v12、FastAcoustic、独立插件和原始 JSON/BTL1 地图。协作规则文件另行确认；不改历史归档为“当前实现”。

F03 的纯文档纠偏可提前独立完成；F02 的测试修正可以随 S1/S2 改动按需进行，但删除旧入口必须晚于消费者迁移。整批验收只在最终代码冻结后做一次，后续仅对影响结论的修改重跑。

### 关键修改位置

以下均复用现有文件；只有现有 fixture 无法表达必要边界时才新增测试文件，不新建生产框架或重复计划文档。

| 行为组 | 实现及接口 | 主要测试 |
|---|---|---|
| 准备与结果完成 | [TaskCoordinator.h](file:///home/ss/workspace/dcp/src/platform/job/TaskCoordinator.h)、TaskCoordinator.cpp、JobRegistry.cpp、JobTable.cpp；C01 获证后才动 JobService.cpp | [TaskCoordinatorTest.cpp](file:///home/ss/workspace/dcp/test/platform/job/unit/TaskCoordinatorTest.cpp)、JobRegistryTest.cpp、[JobServiceTest.cpp](file:///home/ss/workspace/dcp/test/platform/job/unit/JobServiceTest.cpp) 及对应测试辅助 |
| 目录恢复与隔离 | [NodeDirectory.cpp](file:///home/ss/workspace/dcp/src/platform/node/NodeDirectory.cpp)、[PluginCatalog.h](file:///home/ss/workspace/dcp/src/platform/execution/PluginCatalog.h)、PluginCatalog.cpp、PluginService.cpp 及对应声明 | [NodeDirectoryTest.cpp](file:///home/ss/workspace/dcp/test/platform/node/unit/NodeDirectoryTest.cpp)、[PluginCatalogTest.cpp](file:///home/ss/workspace/dcp/test/platform/execution/unit/PluginCatalogTest.cpp)、[PluginServiceTest.cpp](file:///home/ss/workspace/dcp/test/platform/execution/unit/PluginServiceTest.cpp)、[NodeSessionTest.cpp](file:///home/ss/workspace/dcp/test/platform/node/unit/NodeSessionTest.cpp) |
| 流期限与关闭 | TaskInvocationClient.cpp、TaskStream.cpp，必要的同名接口；复用 NodeExecutionService::Task::ClassifyFailure | TaskRpcBindingTest.cpp、TaskStreamTest.cpp、[NodeExecutionServiceTest.cpp](file:///home/ss/workspace/dcp/test/platform/execution/unit/NodeExecutionServiceTest.cpp) |
| 惰性结果 | WorkflowRuntime.cpp、WorkflowContext.cpp、[WorkflowContext.h](file:///home/ss/workspace/dcp/src/plugins/framework/WorkflowContext.h) | WorkflowRuntimeTest.cpp |
| 声学输入 | resources/fastaf/FastAcoustic.cpp；复用原核 set_RunMode，不改通用 Run_Mode 默认 | [FastAcousticTest.cpp](file:///home/ss/workspace/dcp/test/FastAcoustic/unit/FastAcousticTest.cpp)、[FastAcousticPluginTest.cpp](file:///home/ss/workspace/dcp/test/FastAcoustic/integration/FastAcousticPluginTest.cpp) |
| 投影异常 | RuntimeDb.cpp，复用现有 Begin/Commit/Rollback | [RuntimeDbTest.cpp](file:///home/ss/workspace/dcp/test/platform/projection/unit/RuntimeDbTest.cpp) |
| 现行文档 | README.md、src/README.md、[docs/architecture.md](file:///home/ss/workspace/dcp/docs/architecture.md)、[docs/reference.md](file:///home/ss/workspace/dcp/docs/reference.md)、相关模块既有 README；实施后更新 [docs/verification.md](file:///home/ss/workspace/dcp/docs/verification.md) | 交叉核对 VERSION、DcpModules.cmake、协议声明与实际测试清单 |

### 接口、兼容性与非目标

- 保持 C++17、现有目标分层、HTTP v4/RPC v12 线上结构、Model ABI、BTL1 布局；不新增依赖、不放宽告警、不升级语言标准。
- 内部准备/登记结果及测试快捷接口允许收敛，必须同步所有消费者；插件作者的惰性 Call 外观保持，修复其内部所有权。
- 明确可观测纠正：已失租心跳要求重登记/重报；已被替换 UUID 不允许复活；Surface LinearLong 从静默成功变为明确拒绝；真实剩余期限与失败分类按现有合同生效。
- 不新增重试执行、无期限等候、后台周期全量报告、跨重启身份历史持久化或科学计算新功能。
- 不改权限/协作规则/CI/CD，不清理工作区，不提交、推送、部署或发布。

## 验证矩阵与验收标准

| 问题 | 必须新增或补强的证据 | 复用测试目标 |
|---|---|---|
| F01 | 发布后返回前取消；Begin 单次；完成、预留及真实尾部均收敛；针对冲突访问的并发检查 | dcp_platform_job_task_coordinator_test、dcp_platform_job_task_delivery_test |
| F04/F05/F06 | 过期未扫→冲突发布→恢复；A→B→原样 A；旧释放；隔离容量；无无关事件也能重报恢复 | dcp_platform_node_directory_test、dcp_platform_node_session_test、dcp_platform_execution_plugin_release_catalog_test、dcp_platform_execution_plugin_service_test |
| F08/F10 | 缺省与显式 Coherent 等价；显式 Ray 拒绝；Surface long 明确拒绝、Bottom long 不回归 | dcp_fast_acoustic_core_test、dcp_fast_acoustic_executor_test |
| F11 | 两类授权的受控长 RTT、零剩余、较短原期限，成功返回的 deadline 必须仍有效 | dcp_platform_node_task_rpc_binding_test |
| F12/F13/F14 | 裸断流分类一次；新代不被旧流误摘；绑定/子握手收紧；单次主动关闭＋沉默上游；真实回调阻塞不假排空 | dcp_transport_task_stream_test、dcp_platform_execution_service_test |
| F09 | 第一份已消费后第二份迟到仍可用；只读/移动/异常；普通集合保留总额度限制 | dcp_plugin_workflow_runtime_test |
| F07 | 事务中注入一次 C++ 异常，后续有效快照恢复；不暴露部分事务 | dcp_platform_projection_runtime_db_test |
| F02/C01 | 正式接收器的完成、取消、fsync、超时、迟到成功、读取租约与 Stop；旧生产入口已无引用 | dcp_platform_job_registry_test、dcp_platform_job_service_test、dcp_platform_job_executor_test |
| 跨模块 | combined、control_execution、multi_node 的正常计算、超时取消、断流/重登记、停止，结果和所有信用回基线 | dcp_platform_application_test、dcp_platform_application_combined_lifecycle_test、FastAcoustic HTTP 三拓扑测试 |

### 后续实施时执行的命令（本轮均未执行）

使用仓库 [构建入口](file:///home/ss/workspace/dcp/scripts/build.sh) 和 [测试入口](file:///home/ss/workspace/dcp/scripts/run_tests.py)。每阶段先用 --list 核对选择，实际运行时去掉 --list；空选择不算通过。下面给出阶段选择及最终扩大范围的入口，不在每个小补丁重复全套运行。

```bash
DCP_BUILD_JOBS=4 ./scripts/build.sh debug

# S1/S2：按实际改动选择表中目标；示例是准备与期限组。
./scripts/run_tests.py debug --suite platform --regex '^dcp_platform_(job_task_coordinator|node_task_rpc_binding)_test$' -- --parallel 1

# 行为组通过后，跨模块最终验收。
./scripts/run_tests.py debug --suite platform --suite transport --suite plugin_framework --suite fast_acoustic -- --parallel 1
./scripts/run_tests.py debug --suite http-e2e -- --parallel 1

# 最终生产消费者及未改能力回归；不是每阶段重复执行。
DCP_BUILD_JOBS=4 ./scripts/build.sh release
./scripts/run_tests.py release --suite contracts --suite infra --suite transport --suite platform --suite plugin_framework --suite model --suite fast_acoustic --suite scripts -- --parallel 1

git diff --check
```

- 集成验收要求同时观察 HTTP 客户端结果、控制 Job 终态、执行/插件真实退出、流会话及信用归零，不能只看一个回调或 HTTP 错误码。保持原先的“不透明重执行”计数断言。
- 按 [Sanitizer 入口](file:///home/ss/workspace/dcp/test/sanitizers/README.md) 使用独立 ASan/UBSan 树检查声学、流/Workflow 和生命周期；F01 单独考虑 TSan。bthread 栈切换及未插桩 Conan 依赖限制必须写入结果，不能关闭 DCP 报告以获取绿色结论。
- 格式/tidy 仅检查涉及手写文件，工具基线 LLVM 18；接口调整编译对应消费者。若改变目标依赖，执行既有依赖守卫，不把传输依赖重新加到值目标。
- 每个问题必须形成“原用例暴露问题→修复后断言通过→相关正常/失败/停止路径不回归”的证据。复现不稳定或发生已知环境冲突时保留原失败，不以重试一次通过关闭问题。
- C01 的线程删除不是必须完成项；缺少阻塞与尾部证据时保持现状并明确裁决，比无证据删线程更符合可维护性目标。

## 本轮实际验证与覆盖限制

- 审查日期：2026-10-17。实际执行了只读 Git 状态检查和 git diff --check，后者通过；工作区仍只有原有 ExecutionCall.h 修改。它不等于完整格式检查或代码验证。
- 已追踪平台装配、Job/任务树、节点/插件目录、投影、公共任务通信、HTTP 接收与结果下载、文件事务/载荷、插件 Compute/Workflow 和 FastAcoustic 入口的关键正常/失败/关闭链；相关测试用于核对覆盖缺口。
- Model 核心加载/执行边界亦做只读检查，未发现同等证据强度的新问题；不能据此宣称 Model 全面无缺陷。
- 未执行编译、单元/集成/系统测试、实际网络/磁盘故障注入、ASan/UBSan/TSan、性能测量；历史验证记录与已存在测试不计作本轮通过。
- 不是全仓逐行证明：未全面审计部署/打包脚本、第三方 brpc/SQLite 内部、所有 Model 宿主组合与全部科学数值公式；未验证 aarch64 实机、跨机器网络及生产负载。数值参数丢失的具体误差、并发时序和系统退出耗时仍须实施阶段的专项回归。
- 本次仅形成报告与方案，没有修复任何生产问题；代码、测试与文档整改须在进入实施后逐项完成。
