# DCP 全域数据结构与 API 设计审查及整改计划

## 本轮当前范围（2026-10-18，外部copy边界修正）

用户明确resources/fastaf只是外部模型copy，尽量不改内部实现。已撤回本轮全部内核改动及其专属测试，
资源目录与本轮开始时逐文件SHA一致、对HEAD差异为0；verify.py扩域也已撤回。

原58项清单现分为：**45项DCP保留整改（P1=6、P2=21、P3=18）、12项外部上游待办、1项SP14范围撤销**。
不是把12项恢复原实现算作已修复，也不把SP14继续称为验证漏检。
当前逐项状态见[结构化状态](reviews/design-audit-2026-10-18/remediation-status.json)、
[外部副本边界修正](reviews/design-audit-2026-10-18/external-copy-boundary.md)及
[外部上游候选](reviews/design-audit-2026-10-18/upstream-fastaf-candidates.md)。

保留的DCP整改覆盖生命周期/完成权、节点与插件租约、通信、事务、部署工具和必要的宿主/HTTP适配；
不修改外部copy的数学实现、内部布局和旧API。恢复后完整Debug/Release各112/112、ASan/UBSan17/17已通过，
以第11.12节后续实际结果为准。旧“58项全部完成”、旧最终AST及数学修复验收属于撤回前历史快照，不能表示当前代码。

以下第1～10节为原审查冻结依据，第11.1～11.11节为边界修正前的实施历史；
当前交付范围与验证以上述状态及第11.12节为准。初始用户改动继续保留，提交前只纳入本轮DCP整改与对应测试文档。

## 1. 目标、基线与交付边界

目标是由审查者主动检查 DCP 每个自有类型、字段和 API 的业务必要性、正确性及责任归属，
把可删除、可推导、应迁移、可合并和应调整的设计形成有证据的整改批次。
用户判断业务能力和行为取舍，不承担逐字段发现冗余、追踪消费者和安排验证的工作。

本轮日期为 2026-10-18，原生 WSL 读取的初始 HEAD 为 `1466fcfcd8c3ba1bf9866096b1bc96c6c405f30a`。
正式 AST/文件摘要冻结时，关联聊天已提交流式尾部修改，HEAD为 `7c0b94273963f69f6fabb8c9f5cfbfcda5452428`；
下文完整审查基于该提交加已有工作区值。最终逐文件摘要核对，不能把立项HEAD误写成实际解析快照。
工作区存在执行链、身份装配、文档及测试的其他修改；关联聊天仍在验收唯一输入流头与固定结果配置。
全域逐项审查已完成；实施范围按外部copy边界修正，当前状态与实际验证见第11.12节。
审查快照和原始证据保留；实施同步生产、正式调用者、必要测试及现行文档，保留其它已有改动；Git提交按用户后续明确授权执行。
每个整改批次开始时重新记录 HEAD、相关工作区差异和文件摘要。

本计划接续以下现有材料，不替代现行设计，也不把历史结论当当前完成证据：

- [代码可理解性标准](readability.md)：沿用 CR01～CR10；本计划补齐全域覆盖、逐项裁决和整改闭环。
- [现行架构](architecture.md)、[模块职责清单](../cmake/DcpModules.cmake)：确定当前职责和实际生产边界。
- [公共合同与执行链计划](DCP_1017_公共合同与执行链精简实施计划.md)：承接正在实施的行为，不重复立项或回退。
- 工作区既有架构审查报告（保持未跟踪，不随本轮提交）：既有 F/C 编号只是待重新核对的输入；
  以当前实现判断已修复、仍存在、已失效或需补证，禁止将旧 14 项直接复制为当前问题数。

本轮交付覆盖记录、第8节全域执行结果和第9节完整整改队列。逐项审查完成与整改完成分别记录；
不能将已审台账、解析成功或既有测试源码解释为不存在未知缺陷或本轮功能验证通过。

### 非目标

- 不把 `struct` 统一改成 `class`，不为每个字段增加包装类型、getter/setter 或工厂。
- 不以字段数、类大小、函数长度、`shared_ptr` 数量或复杂度分数作为删除理由。
- 不建立通用状态机、通用 Manager/Adapter、审查评分平台或新的运行时依赖。
- 不改变 C++17、HTTP v4/RPC v12、Model ABI、BTL1 或科学数值规则来方便内部整理。
  发现确有必要改变外部行为时，单独说明兼容策略和业务取舍。

## 2. 审查方法：先质疑规则，再判断实现

`ExecutionAssignment` 的案例说明：字段有消费者，只证明实现使用它，不能证明业务需要它。
原先为 `maxResultSize` 辩护依赖父子结果预算继承；继续追问后发现父最终结果和子中间结果没有必然大小关系。
应删除不必要的策略及其整条传递链，而不是只给字段补注释或换个存放位置。

每项设计按以下顺序审查：

| 层次 | 必须回答的问题 | 可接受的结论依据 |
|---|---|---|
| 业务规则 | 为谁提供什么能力？没有它会失去什么实际行为？ | 现行产品合同、有效用例、故障/资源约束；不能只引用当前实现或历史计划 |
| 领域建模 | 对象代表什么？哪些事实独立，哪些由其他事实推导？ | 身份、合法状态、生命周期、数量/字节/物理单位关系 |
| 数据与所有权 | 谁建立、修改和销毁事实？哪里是权威？为何需要这份副本？ | 创建/写入/读取/转移/失效/释放位置及同步边界 |
| API | 调用者需要知道多少内部顺序？参数、结果、失败和完成权是否一致？ | 正式调用点、内联/异步完成、异常与停止语义、必要消费者 |
| 反事实与成本 | 删除、合并、推导或收窄后，哪个真实行为会改变？ | 具体反例；复制/分配/缓存成本及兼容边界，不能用假想扩展兜底 |
| 验证 | 如何证明必要性，如何证明修改不退化？ | 可失败的回归、消费者/集成验证、状态与实际资源释放证据 |

无法说明必要性的项进入“待补证”；它既不能默认保留，也不能直接删除。
“有读者”“已经测试”“防御性考虑”“以后可能有用”都不能单独关闭必要性审查。

### 逐字段审查

字段必须标明它属于原始事实、配置、派生值、冻结快照、缓存、运维投影、资源句柄或协议表示。
逐项核对语义/单位、默认值、合法范围、空值含义、唯一来源、实际消费者、更新与失效规则、所有权和容量计费。
同义字段追溯到同一规则；同名但语义、时间点、信任入口或拥有者不同的字段分别判断。

裁决为：**保留、删除、按需推导、迁移归属、合并表示、收紧建立/变更入口、待补证**。
保留也必须给出理由和反例；同一理由可复用条目引用，但每个字段必须明确关联，不能只写“整个类合理”。
静态/私有字段、嵌套值和枚举成员不能因为不公开而跳过；嵌套类型继续展开审查。

### class、struct 和 API 审查

- 类型：职责是否单一而完整；值、共享资源、运行状态与协议表示是否混杂；是否存在仅转发且无独立责任的对象。
  值对象可以公开字段；需要维护联合不变量时才限制变更入口，不机械添加封装。
- 状态：列出可达的合法组合和迁移，追踪实际维护者；只有生产可达的非法组合才构成具体正确性问题。
  多个独立事实不能为减少 bool/optional 被压成一个枚举。
- 所有权：复制/移动是否复制完成权、释放权或大正文；借用是否覆盖 Controller、Channel、动态库、许可及回调尾部。
  请求完成、算法返回、回调捕获释放、真实排空、逻辑过期和物理回收分别核对。
- API：构造/重载/自由函数/虚函数/回调均覆盖；参数与返回值表达业务意图，错误、空值、副作用和调用顺序可确定。
  自有函数显式参数超过 5 个需处理，但先核对是否有旧入口可删或真实相关值可组合，不用参数袋隐藏问题。
- 科学数据：核对形状、坐标、主序、单位、有限性、量纲、精度和完整交付。
  改公式、浮点运算或累积顺序按数值变更处理，不混为可读性修改。

### `ExecutionAssignment` 的保留项也要继续接受审查

当前顶层只有 `selection/binding/requestId`，不等于自动通过：

- `selection` 继续展开发布和 operation，解释冻结发布、编码来源及最高版本选择规则。
- `binding` 继续展开 task/root/control/node/plugin 身份，核对父子范围、进程替换与迟到消息隔离；
  不能因根任务的 task/root 相同而删除子任务需要的区别。
- `requestId` 追踪建立任务前的调用关联、子取消与响应校验，比较它和 `taskId` 的作用阶段。
  `TaskTree.cpp` 的子调用关联及 `ExecutionCodec.cpp` 的回执关联是取证入口，仍须判断精确传播范围。
- 输入长度来自唯一建流头；本地缓存需说明来源和不可漂移约束。插件固定结果配置与接收方资源额度独立，
  不能将删除 Assignment 字段扩展为删除接收校验、固定配置或实际资源预留。

## 3. 全域覆盖范围与盘点方式

以当前 Git 文件、`cmake/DcpModules.cmake`、`cmake/DcpModuleRoles.cmake`、实际 CMake 目标和构建配置交叉核对。
复用现有模块归属产物，不新建另一份独立的文件归属真相。
现有协作地图中的 `src/modules` 已不在当前工作树；声学实际入口是 `src/plugins/FastAcoustic` 和
`resources/fastaf`。地图差异显式记录，以源码和生产目标判断实际覆盖，不按旧目录名跳过数值边界。

本轮文件初盘点为 `src` 下 108 个 `.h`、82 个 `.cpp`（合计 190 个手写 C++ 文件）和 10 个 `.proto`；受控原核为
19 个 `.cpp`、21 个 `.h` 和 12 个 `.hpp`，合计 52 个源码文件。
Debug/Release 现有编译数据库各有 191 条命令、190 个唯一编译单元：src 82、原核 19、test 78、生成 11。
测试文件清单含 80 个 `.cpp`，其中 `DcpFastAcousticClientTest.cpp`、`DcpFastAcousticExternalTest.cpp`
未入上述数据库；`examples/FastAcoustic/DcpFastAcoustic.h/.cpp` 亦需单列核对。
这些数值只描述文件和现有构建记录，不是 AST 声明数量或已审查数量。
连同 test 的 17 个头/80 个实现、示例的 1 个头/1 个实现，本轮列出的 C++ 文件范围为 341 个。
另有生产 Proto 10 个、测试 Proto 1 个；scripts 的 12 个 Python、4 个 Shell 和无扩展名 dcpctl，
以及 resources/db 的 7 个 SQL/2 个 JSON 等非 C++ 合同须另行盘点，不能用 C++ 文件数涵盖。
文件取数来自 `git ls-files -z --cached --others --exclude-standard` 去重后按路径/扩展名分组；
编译记录来自 `build/{debug,release}/compile_commands.json`，按 `file` 去重。

| 审查域 | 类型与行为重点 | 必须覆盖的边界 |
|---|---|---|
| contracts / 公共 Proto | 发布、能力、选择、绑定、结果、事实、状态及 codec | 业务值与线上表示、默认/未知枚举、字段编号及失败映射 |
| platform/job | 接纳、准备、任务树、排队、完成、结果保留 | 根/子任务、完成权、存储提交、逻辑过期和实际回收 |
| platform/node、execution | 登记、租约、替换、匹配、预留、授权及退出 | endpoint/实例代次、实时容量、取消/迟到报告、独占释放权 |
| transport、api | HTTP、建流、RPC、握手、背压、关联与期限 | 完整正文、信任边界、一次交付、异常断连与真实尾部 |
| plugins/framework | 作者输入/上下文、Compute/Workflow、调用集合及进程装配 | 作者是否被迫填写机制字段、共享预算、等待/恢复和排空 |
| plugins/model、FastAcoustic、resources/fastaf | 包元数据、动态库/ABI、物理 JSON、数值结果及线程池 | 外部格式兼容、库保活、单位/形状、原核所有权和数值基线 |
| infra、projection、application | Payload/文件事务、配置、日志、投影和代次装配 | 拥有/借用、启动回滚、事务异常、权威与非权威来源 |
| scripts、config、resources/db、docker、examples | CLI/JSON/YAML/SQL/包清单、安装计划及公开示例 | 默认值、配置优先级、持久化身份、迁移与回滚、安装消费者 |
| test 及隔离诊断/性能工具 | 消费者、夹具、测试专用入口和重复业务实现 | 不能为测试保留无生产用途的 API；冻结外部期望保持独立 |

### 机械盘点与语义审查分工

1. 文件清单区分自有生产、自有支持/测试、受控外部原核、生成代码、第三方、历史资料及未参与构建文件。
   生成代码审其 Proto/Schema 和生成边界；第三方不做全面内部整改，但审 DCP 对其合同的使用。
   受控外部原核登记全部文件，接口和 DCP 修改部分深入审查，未深入的内部数值范围明确列出。
2. 优先复用已安装的 Clang 18、`clang-query-18`、真实编译命令及现有 module-roles 建立 AST 符号清单，
   结构化导出不足时才增加最小提取脚本，不预设新的工具框架。覆盖完整限定名、种类、定义位置、签名、父类型、
   字段/静态成员、枚举、union、匿名类型、基类、别名、方法/自由函数、模板、嵌套及局部类型；
   构造/析构、复制/移动等特殊成员、operator、函数指针和 std::function 端口也纳入 API。
   namespace/文件静态状态单列归属；lambda 捕获的所有权和完成权归所属行为审查，不把编译器生成闭包当自有新类型。
   前置声明与重复头解析按符号身份去重，匿名/局部项按文件及位置区分，保留构建配置来源。
3. 编译数据库不能代表全部源码：未被 TU 包含的头、条件编译、可选目标、独立诊断和模板定义必须对账。
   对安装/公开头复用真实消费者或独立编译检查；分析失败、缺配置和未实例化范围显式保留，不能静默跳过。
4. Proto service/message/field、HTTP 路由/JSON、Model ABI、YAML、SQL、脚本函数/CLI 和打包清单补独立清单，
   再关联到 C++ 符号和真实消费者。`rg` 只用于发现线索与查引用，不能把正则数量叫作全部类型或全部 API。
5. 机器列清单和候选线索；领域审查者决定语义与必要性。工具不能证明业务策略合理，也不自动删除字段。

盘点产物放 `build/verification/design-audit-2026-10-18/`，记录命令、工具版本、HEAD、相关差异摘要和失败项。
符号/成员台账至少包含下列信息；可用 JSONL 表达成员与证据引用，不要求每个类型新增一篇文档：

```text
symbol_id / parent_id / kind / qualified_name / signature / file / line / source_hash / build_config
module / role / scope_category / business_purpose / rule_owner
fields_or_parameters / invariant / lifecycle / authority / writers / consumers
counterexample_if_removed / decision / evidence / finding_id / review_status
```

保留、候选、待补证、已失效分别记录；整改状态与审查状态分开。
每个符号和成员都有审查结论，才能记入已审分子；“无告警”“搜过一次”不计入。
代码变更使已审条目失效时，按摘要和规则依赖重新打开受影响条目，不能沿用过期结论。

## 4. 完整行为链复核

逐声明台账用于防漏；以下链路用于发现局部合理、组合却不合理的问题。每条都要追到实际资源释放：

1. HTTP 头接纳 → 完整正文 → 根准备 → 有界排队 → 容量选择/预留 → 直接交付 → 授权 → 结果 → HTTP 发送尾部。
2. Workflow 子调用及集合 → 父 activity 交还 → 选取/执行 → 消费或保留结果 → 恢复；小父最终结果与大子中间结果。
3. 登记/续租 → 过期/替换 → 报告恢复 → 路由选择 → 旧调用退出；同 endpoint 的旧消息不能改变新实例。
4. 超时/取消/断连/停止 → 一次通知 → 仍可能运行 → 返回 → 捕获释放/真实排空 → 预留归还。
5. 结果接收 → 文件提交 → Job 唯一终态 → 下载租约 → 逻辑过期 → 物理回收；投影失败不参与调度决策。
6. Model 包/配置 → 静态身份 → 动态库 → ABI 调用 → 结果限制 → 真实退出后卸载。
7. 声学 JSON → 物理校验/有效默认 → 线程组/数值求解 → 完整数值场 → BTL1，及失败无部分交付。
8. 配置/组件清单 → 构建/安装 → 启动 → 故障恢复/重装/卸载；失败不破坏非自有文件及现有实例。

跨模块复核用实际维护任务作纸面演练，例如修改一个操作上限、替换实例、增加物理参数或改变保留期限。
记录需要修改的规则拥有者、必要转换和消费者；出现无理由的多点同义修改才立项收敛。

## 5. 首轮取证记录与最终条目的关系

以下保留立项时的六个样本，作为审查演进记录；当前裁决、优先级和验收以第9节为准。
DA01→PG01，DA02/DA06→PL09，DA03→PL12，DA04→PG03，DA05→PL11，不重复计入整改项。
初轮未运行反例；后续实际探针及全量结论见第8、9节。

| 编号 | 优先级/证据 | 当前问题与位置 | 拟议完整改动及保留条件 | 验收 |
|---|---|---|---|---|
| DA01 | P2，静态确认无生产读取 | `ModelPackage.h:36/39` 的 `normalizedName/algorithms` 只有派生写入；`ModelPackage.cpp:71–92/155/200–214` 规范化、排序去重；`ModelMain.cpp:58–73` 不消费 | 删除两个内部字段与无消费计算；保留 name 校验、双版本回退、路径/ABI/容量合同。外部 `function` 键继续保持当前接受范围，不改变包格式 | ModelPackage、Executor、Process 及 CLI；名称/双版本、路径逃逸、符号链接、容量/元数据额度；缺失/数组/混合/非数组 function 的接受行为 |
| DA02 | P2，重复入口静态可见，需完整消费者核对 | `JobTable.h:54–62` 的 ExecutionOutcome/TaskReport 两套 CompleteJob；`JobTable.cpp:155–168` 转换；`JobRegistry.cpp:109–123` 另保留旧正文入口；旧报告 F02 有重叠 | 以正式 TaskOutcome→TaskReport+存储元数据链为基准迁移测试，裁决旧入口后删除；同时处理相关完成 API 超过 5 参数的问题，只组合真实相关值，不增加转发层 | 成功/重复完成、发布失败、发布时取消/超时、原结果不二次发布；正式 JobService/HTTP 消费者 |
| DA03 | P2，内部 API 误用风险，未见生产重复释放 | `NodeDirectory.h:18–25` NodeLease 可复制/改写；`NodeDirectory.cpp:658–669` Release 不消费释放权；生产 `NodeService.cpp:176–183` 已包装为 NodeReservation | 优先收窄原始 lease/释放操作访问，或使用不可复制且被消费的释放权；复用现有 NodeReservation。保留退役实例槽位共享寿命，不新增 Wrapper；目录保持纯值规则，锁和 owner 生命周期留在外围 | 移动赋值、所有者先退出、替换后旧预留释放、各计数只归还一次；证明当前正式路径不退化 |
| DA04 | P3，接口范围过宽候选 | `WorkflowContext.h:114–117` 接收完整 ExecutionBinding，`WorkflowContext.cpp:13–22` 只取 rootTaskId/taskId；`WorkflowRuntime.cpp:807–809` 构造多个空字段 | 核对作者真正需要的溯源事实和现有类型后收窄接口；不为消除空值单独增加包装层；完整执行身份仍由运行时维护 | Compute/Workflow 上下文溯源、无绑定内部路径、根/子调用、取消/期限消费者 |
| DA05 | P3，返回合同表达候选 | `NodeExecutionService.h:83–85` QueryDelivery 同时返回 optional 阶段和 bool 输出；实现 `:1317–1332` 同锁采样；生产 RPC `PluginInvocationRpc.cpp:261` 不取 bool | 先裁决输出事实的正式用途。若仍需要，返回明确的同次快照；若仅为旧测试服务，迁移到正式可观测行为后删输出参数。不能将 Cancelled 等同于从未授权 | 未授权接收、授权成功、授权后取消、未知任务/错误实例；RPC 查询不得产生新授权 |
| DA06 | 待裁决，状态建模审查入口，尚无非法组合证据 | `JobTypes.h:45–67` 的 state/result/resultExpired/executionCode/failureStage/finishedAt；主要变更由 JobTable 维护 | 先建立合法组合表，核对写入/快照与实际回收，再决定是否存在整改问题并赋优先级。成功 iff 有结果已受约束，不因字段多直接重构 | 逻辑过期先于 Sweep、发布期间期限、取消终态、读取租约继续有效；与 DA02 共用消费者取证 |

DA01 的 `normalizedName` 当前仅在 `ModelPackageTest.cpp:109` 有读取断言；它不构成保留生产字段的理由。
`algorithms` 的 `function` 提取当前没有拒绝型校验；实施时不得借删除派生字段顺带改变外部输入政策。
上述反事实和消费者核对已随全域审查完成：JobRecord 多个状态事实有独立含义，不能整体删除；
无消费者的墙钟链及旧完成入口进入 PL09，其余独立状态保留。不将候选数量当缺陷数量。

### 首批明确保留的设计

- `Payload.h:16–39` 的内存/文件互斥表示与移动所有权，避免正文来源冲突和无计费复制。
- `FileStore.cpp:36–96/201–213` 的共享文件与读取租约，保证逻辑删除、Store 退出后已有读取仍有效，
  最后使用者退出才归还物理文件与额度。相关行为见 `PayloadTest.cpp:174–207`。
- `WorkflowRuntime.cpp:136–177/206–228` 的结果阶段与内存/总保留额度各有计费对象，不能合并成单一大小。
- `TaskStream.cpp:249–283/347–475` 的角色阶段资源和回调尾部，分别维护互斥资源、一次完成权和真实关闭。
- 投递取消与曾获执行权独立；`NodeExecutionServiceTest.cpp:533–548` 已有消费者断言两者可以同时成立。
  这些是本轮审查的保留理由和验证入口，本轮没有重新运行这些测试。

## 6. 执行阶段、依赖与交付

| 阶段 | 交付与完成条件 | 依赖/风险 | 验证方式 |
|---|---|---|---|
| S0 基线和范围对账 | 固定实际文件/目标/配置、工作区差异、外部合同及既有任务状态；旧发现去重/重核 | 关联执行链仍在变化；不混用旧代码行号和测试结果 | 原生 Git、文件摘要、CMake 归属清单与当前生产入口对账 |
| S1 全量声明盘点 | 形成符号/成员/API 台账；每个范围文件都已分类，缺 TU/配置/解析失败显式列出 | compile_commands 不覆盖所有头和条件分支；不能用正则补报“全部通过” | 声明/成员与文件分母双向对账，抽查嵌套/局部/模板/别名及全部外部合同类型 |
| S2 按领域逐项裁决 | contracts→job/node/execution→transport/api→framework/具体插件→infra/装配/脚本；所有字段/API 有理由、证据和裁决 | 按文件归属划审查边界；跨模块规则统一整合，不并发改同一文件 | 真实创建/消费者/释放链、合法状态表、删除反事实；保留/待补证也入台账 |
| S3 跨域复核 | 完成第4节行为链；复核共同事实、策略必要性、遗漏状态和资源尾部 | 局部合理仍可能组合错误；源码变化重新打开受影响条目 | 规则变化演练、正常/失败/竞争路径核对；高风险结论独立复核 |
| S4 整改裁决与排序 | 每项有问题证据、目标行为、目标方案、兼容影响、文件/消费者、验证和依赖；按完整行为分批 | 先区分删除机制和改变业务规则；无收益或证据不足的候选不强制实施 | 回答仓库四项重构验收问题；明确保留及未决项，禁止只按问题数排补丁 |
| S5 分批实施 | 同批同步规则拥有者、实现、调用者、必要测试及现行文档；按第10节依赖批次执行 | 生命周期/协议批次跨模块；先补回归再改实现，不只改声明 | 受影响编译、格式、定向消费者和失败/竞争回归；有协议变化扩大集成 |
| S6 最终验收和交接 | 源码冻结后相关组合回归、台账失效检查、剩余风险与覆盖缺口明确 | 旧通过、空选择、环境失败和未重新插桩不能算通过 | 按下节记录实际命令/退出码/数量/日志；全域审查完成与整改完成分别宣告 |

S1～S3 是全量覆盖，不能永远停留在风险抽样。审查可按领域并行；相同规则及跨模块结论由主审统一裁决。
全域审查冻结时未启动S5；后续用户授权完整实施并允许必要不兼容，S5/S6现均已完成。
实施按第11节记录推进，未逐项等待字段编辑确认；最终58项验收见第11.11节。

## 7. 验收与防止再次依赖人工追问

### 覆盖验收

- **文件覆盖**：范围文件全部有归类；未参与构建、生成、外部和历史文件都有明确处理方式，不能默认排除。
- **声明覆盖**：每个自有类型、成员与 API 都有已审/待补证状态；待补证不能计作审查完成。
  报告分母、分子、缺配置/解析失败和外部未深入范围，不以“发现若干问题”冒充全域审查。
- **行为覆盖**：第4节逐条有当前代码证据和必要验证；每个高风险结论追至真实资源释放。
- **整改闭环**：已确认项有补丁或有理由的保留/延期裁决；已实施项须有回归和当前消费者结果。
  审查完成不等于所有候选必须改，也不承诺软件不存在未知缺陷。

### 实施验证

沿用 [verification.md](verification.md)，按变更影响选择实际命令，不为纯文档新增镜像测试：

```bash
./scripts/build.sh debug
./scripts/run_tests.py debug --suite <实际套件> --regex '<精确且非空选择>' -- --parallel 3
python3 scripts/verify.py format <本轮修改的手写C++文件>
python3 scripts/verify.py tidy --mode debug <涉及的实现单元>
python3 scripts/ci/check-target-dependencies.py --build-dir build/debug
git diff --check
```

审查冻结时`scripts/verify.py`未纳入`resources/fastaf`，该缺口已作为SP14/P2整改：
显式选择、`--all`与tidy头过滤共用受维护来源，现包含`resources/fastaf`；生成文件、其他resources与仓库外链接仍拒绝。
LLVM18格式及19个原核TU的真实编译配置分析已完成；选择范围的正负例由`dcp_scripts_verify_test`覆盖。

公共合同/协议/API 变更扩大到正式消费者与本地/远端集成，必要时 Release；所有权/并发变化选择
ASan/UBSan/TSan 或确定性竞争回归，并明确环境可执行范围。数值变化使用冻结输入和独立参考，
容量/性能收益用实际峰值和代表场景测量。没有测量不宣称性能改善，ASan/UBSan 不代替数据竞争证明。
记录实际命令、选择数量、退出码、日志、失败和未覆盖，历史验证不复用为当前通过。

### 后续增量审查

新增或变更的类型、字段和 API 同步检查：业务理由、事实来源、合法状态/所有权、删除反事实、消费者和验证。
复用本台账或 PR/已有计划中的证据；无需每个小改动创建独立文档。
CI 只对可以可靠判定的声明覆盖失配、归属、依赖和机械规则报错；业务合理性仍需人工或 Agent 审查。
先完成本次全量基线，再按变更持续审查，避免每次依赖用户发现下一个 `ExecutionAssignment`。

## 8. 全域执行记录与证据边界

本轮审查按实际源码覆盖 C++ 声明和实现、全部10份生产 Proto及1份测试Proto、Python、Shell、CLI、HTTP/JSON、
YAML、SQL、CMake、Conan、安装/部署清单、测试夹具及独立示例。现行目录为
`src/plugins/FastAcoustic`、`resources/fastaf`，没有沿用旧地图中的 `src/modules`。
源码基线为上文 HEAD 加冻结工作区；生成代码按其输入合同审查，第三方库和 `.offline-env` 环境缓存
不作为 DCP 自有内部设计整改对象，DCP 使用边界仍在审查内。外部 Global 模型桥仅审本仓库公开接口和消费者，
不宣称审完另一个仓库。受控 fastaf 全部52份 C++文件已读，未完成声学公式的独立数学证明。

### 可交接产物

| 领域 | 文字报告 | 逐项裁决 |
|---|---|---|
| 公共值/非流通信 | [contracts-transport.md](reviews/design-audit-2026-10-18/contracts-transport.md) | [773条逐声明台账](reviews/design-audit-2026-10-18/contracts-transport-ledger.jsonl) |
| 公共线上合同 | 同上；真实 protoc descriptor 对账 | [221条协议成员/API台账](reviews/design-audit-2026-10-18/public-protocol-ledger.jsonl) |
| Platform 全部领域 | [platform.md](reviews/design-audit-2026-10-18/platform.md) | [类型、字段、API及内部Proto/SQL](reviews/design-audit-2026-10-18/platform-ledger.jsonl) |
| TaskStream 全实现 | [transport-stream.md](reviews/design-audit-2026-10-18/transport-stream.md) | [角色、状态、字段、API和参数](reviews/design-audit-2026-10-18/transport-stream-ledger.jsonl) |
| 插件框架/Model/FastAcoustic/原核 | [plugins.md](reviews/design-audit-2026-10-18/plugins.md) | [逐声明与111份源码记录](reviews/design-audit-2026-10-18/plugins-ledger.jsonl) |
| infra/脚本/配置/构建/测试/示例 | [support.md](reviews/design-audit-2026-10-18/support.md) | [逐类型、成员、API与非C++合同](reviews/design-audit-2026-10-18/support-ledger.jsonl) |
| job/execution手写测试补审 | [tests-platform-execution.md](reviews/design-audit-2026-10-18/tests-platform-execution.md) | [842符号逐项台账](reviews/design-audit-2026-10-18/tests-platform-execution-ledger.jsonl) |
| 插件/声学手写测试补审 | [tests-plugins.md](reviews/design-audit-2026-10-18/tests-plugins.md) | [926符号逐项台账](reviews/design-audit-2026-10-18/tests-plugins-ledger.jsonl) |
| 传输手写测试补审 | [tests-transport.md](reviews/design-audit-2026-10-18/tests-transport.md) | [286符号逐项台账](reviews/design-audit-2026-10-18/tests-transport-ledger.jsonl) |

最终统一覆盖和文件摘要见 [coverage.json](reviews/design-audit-2026-10-18/coverage.json)；
508份范围文件的归属与SHA见 [source-manifest.jsonl](reviews/design-audit-2026-10-18/source-manifest.jsonl)，
完整整改表的结构化副本见 [findings.json](reviews/design-audit-2026-10-18/findings.json)。
可重复取证命令、解析结果和探针日志放在 `build/verification/design-audit-2026-10-18/`。
台账按符号身份关联声明/定义，包含局部/嵌套类型、union、特殊成员、模板、别名、静态状态及回调参数；
GTest 自动生成类/构析构单独分类，具名测试正文按消费者审查，不能借生成符号虚增自有设计覆盖率。
本轮声明分母为22,226：其中13,793项自有声明（含663个定义类型、2,726字段、344枚举成员、
2,812成员/自由/模板API和6,717参数声明），另有850具名测试正文、7,535个GTest生成项及48个gflags union/字段。
参数声明含头/实现各自的源码身份，不能累加后当作某API实际形参个数。341份C++文件中340份有声明位置；
`src/infra/log/Log.h`仅宏，按真实宏调用及LogMacroTest合同另审。独立测试手写实体另见
[传输夹具](reviews/design-audit-2026-10-18/tests-transport.md)及平台/插件测试补充台账，避免被宏分类吞掉。
统一检查要求每个symbol_id自己的记录带裁决及理由；仅列在消费者引用或TestBody局部清单不计已审。
Python另按43份实际源码对账44个class、866个函数（其中87个async）和1,239个参数声明，
具名属性、方法别名、CLI/JSON/YAML/SQL及示例HTTP合同补在support台账，不以C++清单代替。

### 实际验证

- 真实 Debug 编译参数的180组自有 TU 配置，加独立示例/外部桥消费者3组，用 libclang18 解析；最终183组均无解析错误。
  Debug/Release 原编译数据库各191命令/190唯一TU；生成的11个TU不冒充自有类型。
  AST专用 GCC15 路径适配及一个测试的 unused-lambda-capture 降级仅影响解析命令，保留首次失败日志，未改工程 `-Werror`。
- 六份公共 Proto 用工程已有 protoc 生成 descriptor 后逐字段/service/RPC 对账，退出0；没有引入 Python protobuf 或新依赖。
- CT01 实际头消费者输出 `default_succeeded=1 encoding=0 receipt_instance_empty=1`；CT02 重新编译当前客户端，
  loopback RPC 延迟600ms/返回1000ms时输出 `confirm_success=1 confirm_deadline_expired=1 claim_timeout=1 drained=1`。
- PL02/PL03/PL04 直接消费当前目录实现，分别确认失租节点恢复冲突、旧UUID反向替换及恢复未产生变化通知。
- PL06 重新编译当前NodeExecutionClient，无网络早拒绝探针输出 `notifications=2 drained=1`，确认回调抛异常后二次通知。
- PG04 用正式 FastAcousticLocal 入口复现 Cerveny 单/双接收点的 UBSan 非法浮点转整数；
  PG05/PG06 对实际原核头复现误释放借用内存/边界getter越界。PG11 实际构造输出两个衰减单位默认不同。
  探针只插桩相关实现并链接现有原核库，不能称全core Sanitizer重建；即使进程退出0，含UBSan诊断也不是通过。
- SP03 用全内存 mock 调用现有 rollback，确认首项恢复失败后未尝试另一项；未写真实配置、未启动/停止既有服务。
- 各台账执行 JSON/声明覆盖检查，最后核对源码摘要与文档格式/链接；实际终检结果记录在 coverage.json。

以上运行是确认反例及清单有效性，问题均未修复。没有运行全仓构建、完整 CTest/系统测试、TSan、
完整数值基线或性能测量；已有95模块等其他聊天结果不算本轮验证。Windows Git 的 UNC 权限位误报未作真实状态依据，
使用原生 WSL Git；未修改全局Git配置。

### 八条完整行为链的裁决

| 第4节链路 | 组合复核结果及整改关联 |
|---|---|
| HTTP→根任务→结果发送尾部 | 保留头接纳/正文预算/入口许可/下载租约的独立归还；PL10收窄请求元数据，PL01/PL06处理完成权。 |
| Workflow子调用→交还→消费/恢复 | 父最终结果与子中间结果无大小继承要求；保留集合总保留/内存保留两种预算及activity交还；PG02/PG03收窄重复身份。 |
| 登记→过期/替换→报告→旧退出 | 旧实例容量槽必须保活；PL02/PL03/PL04修复可调度事实恢复与代次隔离，PL08补准确退役。 |
| 取消/断连/停止→通知→真实尾部 | 结果通知、曾授权、算法退出、通信排空不能合并；CT02、ST01～03、PL01/PL06/PL12、SP06分别落实边界。 |
| 文件提交→唯一终态→逻辑/物理过期 | 保留原预留提交和租约跨过期；PL09只删无读者墙钟/旧入口，SP04仅推导指标，PL05隔离投影事务失败。 |
| Model包→身份→ABI→退出卸载 | 保留路径/ABI/符号/结果限制及动态库尾部；PG01删过程缓存，PG12隔离为身份合同候选，不提前强加新包字段。 |
| 声学JSON→默认/网格→计算→BTL1 | PG04/PG11处理尺寸与单位实际前提；PG05～07及PG14/15区分旧公开API与正式calculate；旧字段兼容不能顺带破坏。 |
| 构建/配置→安装→启动→恢复/卸载 | SP03逐文件回滚，SP05/SP09统一当前元数据和系统断言；保留pid/start_ticks/可执行文件三事实及耗尽锁存。 |

## 9. 完整整改队列

审查冻结时共54组裁决，均未实施；当前实施状态以第11节及结构化进度为准。P1优先处理当前行为的重大正确性问题，P2处理确定缺口/条件资源风险，
P3处理低风险表达及简化；优先级与证据强度分别列出。静态确认不冒充运行复现，
旧公开 API 缺陷不冒充当前 HTTP 已触发；接口仅在有真实业务职责与收益证据时保留，历史公开或兼容性本身不是保留理由。
每组对应的逐字段/API理由、所有消费者、完整代码片段和保留反例见第8节台账及领域报告。
PG12等已审合同候选保留明确的实施前决策条件；这类条件不算未阅读的符号，也不按确定缺陷强行修改业务政策。

### 公共合同与非流通信（CT01～CT07）

| 编号/优先级/证据 | 当前问题与代码证据 | 目标设计、完整整改及业务边界 | 验收条件 |
|---|---|---|---|
| CT01 / P2 / 已复现 | `src/transport/TaskExecution.h:71–74/109–116` 默认variant首项为不完整TaskSuccess，直接IsSucceeded；正式入队当前显式赋完整值 | 默认改ExecutionFailure，或证明确无默认需求后禁默认；保留move-only正文和合法零字节成功 | 默认不成功，显式成功有编码/回执；Job/Workflow队列及真实流消费者通过 |
| CT02 / P1 / 真实本跳RPC复现 | `TaskInvocationClient.cpp:575–582/655–663` 用startedAt+allowed-elapsed，重复扣RTT；成功确认可给过期deadline，Claim误超时 | 统一取min(原期限, startedAt+allowed)，按当前时间复核；不重授、不透明重试，无线上字段变化 | Confirm/Claim均覆盖RTT大于返回剩余一半、原期限更短、零剩余、丢包查询；资源正常排空 |
| CT03 / P2 / 静态确认 | `TaskInvocationClient.cpp:236/256` State.endpoint只写；`:56–59`构造已验证不变方法，`:333–341/415–417`再次查空不可达 | 删死字段和两处重复分支；保留Channel地址拥有及Confirm/Claim角色检查 | 错方法/服务/消息仍在构造拒绝；调用取消、关闭和真实尾部消费者通过 |
| CT04 / P3 / 接口收窄候选 | `ExecutionCodec.h:79–82` WriteTaskReport六参数，失败测试需多个占位空值；`.cpp:588–615`反复传冻结上下文 | 优先复用现有Assignment/StreamContract；失败不伪造成功上下文，不为凑5参数造Wrapper/参数袋 | 全部TaskStream/PluginTaskDelivery/Codec消费者迁移；错误关联/实例/版本/编码仍拒绝，无正文复制 |
| CT05 / P2 / 静态确认 | `ExecutionCodec.cpp:20–32/227–238/351–358` 未知编码/phase降为未指定，未知kind/visibility回退Compute/Public | 转换处显式枚举映射并拒绝未知；不重复全量校验，合法线上编号保持 | 全合法枚举往返不变，非法值不输出假成功/假Public；登记/报告消费者通过 |
| CT06 / P3 / 文档漂移 | `src/contracts/protocol/README.md:13/31–36`仍Fetch/Offer/fetch_id；`TaskInvocationClient.h:40`仍称确认发送长度；src/README仍列已删modules/acoustic | 按ExecuteTask、唯一流头、原授权/原结果恢复及实际CMake目录重写现行说明；不改历史归档 | 对照实际descriptor/调用者/目标，旧RPC不恢复，无需镜像功能测试 |
| CT07 / P3 / 可选简化 | `TaskInvocationClient.cpp:115–139/418–424`四种RPC拥有结构重复permit/request/response/controller | 现有模板可收敛RpcCall<Request,Response>；收益不足则具理由保留；不建继承/服务 | Permit最后归还；Confirm/Claim/Query/Report/Cancel/握手及阻塞回调尾部均不提前排空 |

### Platform（PL01～PL14）

| 编号/优先级/证据 | 当前问题与代码证据 | 目标设计、完整整改及业务边界 | 验收条件 |
|---|---|---|---|
| PL01 / P1 / 静态竞争确认 | `TaskCoordinator.cpp:467/1181–1191`发布可取消Call后无锁读失败槽/换done；`:391–405/727–794`可并发消费同槽 | 准备直接返回成功/失败，绑定可见前建立最终完成权，删同步失败槽和发布后换装；保留取消门闩/真实尾部 | 固定绑定已可取消、准备未返回窗口；根/子取消与Begin竞争，通知一次、信用回归，必要时TSan |
| PL02 / P1 / 目录层复现 | `NodeDirectory.cpp:91–102/120–127/186–188`失租节点直接续租恢复旧路由，绕开失租期间已接纳的冲突发布 | 拒绝失租心跳，重登记先撤旧报告可调度性，再由完整报告校验恢复；旧容量不清零 | 受控时钟验证冲突/无冲突恢复、迟到旧释放和最高版本不回退 |
| PL03 / P1 / 目录层复现 | `PluginCatalog.cpp:63–81/109–119`A被B替换后，迟到A重登记能反向替换B，退役容量不表达不可恢复身份 | 区分可恢复失租与被替换身份；目录代次内有界防护，不靠无限历史/反向Probe/新协议 | A→B→迟到A，有/无在途及末次旧释放后、清扫/Clear、记录容量满均不反向替换 |
| PL04 / P2 / 目录前提复现+事件链静态 | `PluginCatalog.cpp:88–90`过期恢复仍幂等；`PluginService.cpp:99–106`只通知IsChanged，NodeSession脏集合去重可漏恢复 | 登记幂等与在线集合变化分别表达；恢复触发重新快照，不用周期报告掩盖漏事件 | 控制已收到不含A集合后，无其他变化恢复A，路由恢复、旧信用保留 |
| PL05 / P2 / 异常条件风险 | `RuntimeDb.cpp:394–440/346–371`事务仅SQL失败回滚；JSON/分配抛异常后`NodeProjection.cpp:84–89`重试可能仍在事务 | 局部事务RAII守卫处理所有未提交退出，不引入数据库框架 | 事务内一次C++异常后下次提交成功，外部仅完整旧/新快照 |
| PL06 / P2 / 当前实现探针复现 | `NodeExecutionClient.cpp:253–285/329–339`早拒绝done抛异常，外catch再次done，实际notifications=2/drained=1；正式上层通常隔离但本API违反一次合同 | 先消费完成权，再在独立异常边界调用；不能二次回调报告第一次异常 | 绑定/期限拒绝及内联/异步完成，done抛异常调用次数仍一 |
| PL07 / P2 / 分配失败条件风险 | `TaskCoordinator.cpp:467–490`树/索引/信用提交后复制boundMetadata，ownsCall尚未置位；异常无法完整回收 | 先完成可抛准备再原子提交，或现有对象内完整回滚；同批核对NodeDirectory报告/Service插入后复制边界 | 每个提交点注入一次失败后树/路由完整、信用归还、后续成功；不建通用事务层 |
| PL08 / P2 / 静态资源保留风险 | `NodeExecutionRpc.h:73`、`.cpp:101–129`发布Channel缓存无退役；`ExecutionRuntime.cpp:67–70`仅淘汰控制缓存 | 接现有准确endpoint+UUID退役事件或有界淘汰；在途共享旧通道继续有效 | 不同端点轮换有界，同端点新代不被旧事件删除，无持有者旧通道释放 |
| PL09 / P2 / 无消费者链确认 | `JobTypes.h:43/56–58`墙钟字段、`JobService.h:28`返回retention只写；`JobTable.h:54–63`/`JobRegistry.cpp:109–123`旧完成入口及快捷退出仅测试 | 迁正式CompleteTask/ReportExecutionState后删旧入口和墙钟注入链；核对同代retention来源，自然降参；保留单调TTL/逻辑过期/读取租约 | 发布中取消/超时、重复完成、原预留不二次发布、过期先于Sweep、下载跨过期可读 |
| PL10 / P3 / 无消费者确认 | `HttpTypes.h:22–26`、`HttpServer.cpp:561–579`复制query/headers无读；method/path只用于Server/替代测试 | 删query/headers，核对后method/path留Server局部；保留route/body/接收时间/停止/预算移交 | 原字节、405/Allow、HEAD/POST、别名及取消；响应headers仍保留 |
| PL11 / P3 / 无消费者/派生副本 | `NodeExecutionService.h:83–85`bool输出仅测试；`NodeExecutionRpc.h:76`固定capacity副本；LocalTask.inputEncoding `.cpp:205/366`、`NodeTypes.h:87` pluginEndpoint无正式读 | 迁正式授权断言后删bool或有真需求改同次快照；删固定/无读副本；保留Cancelled与曾授权独立、真正插件端点/编码 | 未授权/已授权后取消/错误实例，容量不变、正式目录/通信消费者通过 |
| PL12 / P2 / API误用风险 | `NodeDirectory.h:18–25`NodeLease可复制/改写，`.cpp:658–669`重复Release可计数下溢；生产已有Reservation防护 | 收窄释放或消费不可复制权，复用NodeReservation；目录纯值、同步外围、旧槽shared寿命保留 | 移动赋值、owner先退出、替换后旧释放、计数仅归还一次；不声称已发现生产重放 |
| PL13 / P3 / 文档漂移 | api README配置策略、`RuntimeDb.h:42–57`版本、`TaskInvocationRpcSupport.h:20–34`删参、Service.h:86剩余期限注释过时 | 对齐Loader/Schema9/当前Assignment，不改历史正文 | 当前配置、协议和注释逐项对照，纯文档不新增镜像测试 |
| PL14 / P3 / 接口配对简化候选 | `ControlRuntime.h:31–35`构造六参，localExecution/localPublication正式仅同代成对或双null；cpp:89/100/123只查前者即解引用后者，允许无需求半配置 | 直接借用已有可空ExecutionRuntime*替代两参数/成员，同application且头已依赖，不新建bag；保留execution先构造、control后BindControl的次序 | control-only缺失能力、combined本地派发/取消及整代停止/重启；真实服务先后退出寿命不变 |

### 流式通信（ST01～ST04）

| 编号/优先级/证据 | 当前问题与代码证据 | 目标设计、完整整改及业务边界 | 验收条件 |
|---|---|---|---|
| ST01 / P1 / 静态确认并独立复核 | `TaskStream.cpp:1254–1258`裸on_closed直接Deliver，绕过`:735–739`分类；`NodeExecutionRpc.cpp:294–307`安装失联政策，Service:1220–1239将TransportFailure/InstanceMismatch改Unavailable，Timeout不变 | 统一先领取同一完成权并确定原因，再锁外用已有CallbackTail快照分类/交付一次；roles已move不能重新取，Fail先分类的竞争也须处理，分类异常保留原失败 | 有效握手后远端裸关闭：classify/complete/closed各一次、准确实例政策生效、尾部释放；与Fail/主动Cancel竞争不双分类、不误摘健康实例 |
| ST02 / P2 / 静态确认 | `TaskStream.cpp:1445–1473`bound分支只验证remaining，selected分支才按startedAt收紧；本地仍可等原长截止 | 拥有型握手提供受控的仅收紧入口，统一min；不放宽BindContract精确匹配、不额外复制可漂移截止、不重复扣RTT | bound/selected较短/相等/更长/零期限及握手耗时，不刷新窗口，较短期限终止本地流 |
| ST03 / P2 / 有对端前提的静态风险 | `TaskStream.cpp:2304–2306/2251–2267`Relay主动Close/Cancel也保留上游等拒绝消费，沉默上游可滞留到原期限 | 区分握手拒绝交付与主动终止，后者关两端等真实尾部；自然失败等待明确上界 | 不消费错误且长期限的真实上游，Close/Cancel有界排空；原拒绝码仍可读、在途安全、一次通知 |
| ST04 / P3 / 无消费者确认 | `TaskStream.cpp:296/857`Outgoing.schema只写，`:610–615`Control仅返回空帧；`.h:94`Execute别名无使用 | 删schema/Queue参数、空包装和无用别名；保持冻结输入编码和terminal编码 | 编译全部消费者，现有正文/ACK/拒绝测试；公开C++外部源码兼容检索，无新Builder |

### 插件与受控声学原核（PG01～PG16）

| 编号/优先级/证据 | 当前问题与代码证据 | 目标设计、完整整改及业务边界 | 验收条件 |
|---|---|---|---|
| PG01 / P3 / 无生产读确认 | `ModelPackage.h:36/39`normalizedName/algorithms派生无读，cpp:71–92/155/200–214仍计算；directory可局部 | 删无读成员/过程计算，保留name校验、双版本回退、路径/ABI/容量；function键接受范围不变 | Package/Executor/Process/CLI，名称、双版本、路径逃逸/链接、ABI/额度及function所有现有接受形状 |
| PG02 / P3 / 重复事实确认 | `PluginRuntime.cpp:31/303/306`Request.rootTaskId只为准备校验，binding已有，`:327–336`继续使用绑定 | 直接校验metadata.binding后删重复字段；作者Context的溯源root保留 | 根/子绑定拒绝、作者上下文溯源、预算/取消及运行消费者不退化 |
| PG03 / P3 / API收窄候选 | `WorkflowContext.h:114–117`收完整Binding，cpp:13–22仅用root/task；Runtime:807–809填多个空字段 | 核对作者需求后收窄真实溯源输入；不拆成六参、不增只为两个字符串的包装 | Compute/Workflow上下文、无绑定内部路径、根/子、取消/期限 |
| PG04 / P2 / 正式本地入口UBSan复现 | `input_Sz_Rz_RR.hpp:37–44`仅NRr>2设Delta_r；`influence.cpp:901–905/220–221`Cerveny小轴除零转整数，正式调用仍返回成功 | 明确单/双/不等距轴定位规则并修实际计算，不用补0掩盖；保持BTL1维度/单位 | Fill/Minimum/WKB×0/1/2/多点/不等距轴，有独立参考、无UBSan、失败不交部分结果 |
| PG05 / P2 / ASan复现，旧公开API | `bhc_params.h:1024–1069`Field_output.create先改新拥有模式再clear旧Data，浅→深误free、深→浅漏；非法尺寸污染状态 | 按旧拥有权释放、先临时建立后提交，定义view/owned及copy/move；正式calculate未调旧getter不夸大HTTP影响 | 深浅互换、非法维度、复制/移动/分配失败，借用不free、拥有仅释放一次，无Sanitizer诊断 |
| PG06 / P2 / 越界复现，旧公开API | `input_boundary.hpp:379–405`get_ATI/BTY分配N−2却写N−1 | 统一真实非guard点数用于分配/循环，保留顺序；与PG14同批核对 | 0/2/3/多点、两端guard，返回无guard，无ASan/容器越界 |
| PG07 / P2 / 分配异常静态风险 | `bhc_interface.cpp:301–317/353–359`多次裸new构造失败不析构旧拥有；`bhc_params.h:745–774`RayInfo第二分配失败泄漏 | 临时unique_ptr/容器再提交，保持地址/真实使用尾部；不扩建资源框架 | 各分配点失败后无泄漏、原对象不损坏、正常计算和复制移动结果不变 |
| PG08 / P3 / 重复映射候选 | `resources/fastaf/include/ray_region_analyzer.h:69–92`与`src/convergence/ray_region_analyzer.cpp:18–41/244–265`私有RayPoint同21字段逐项复制 | 真实语义一致时复用现有类型或语义别名；保留CSV输出过滤/排序，不新转换层 | 既有features/收敛分析/CSV内容与顺序一致 |
| PG09 / P3 / 外部兼容候选 | 原核paramsBase/outputBase空虚钩子，bhc_interface按值具体类型内部无替换需求 | 内部可去无用途继承；先核外部继承/ABI消费者，无法无损迁移则记录保留 | 真实外部源码/ABI对照，去虚接口后所有消费者/析构/数值不退化；不默认全删 |
| PG10 / P3 / 死字段/兼容候选 | `bhc_params.h:875/917/920/932`等无消费参数；AnalyzerOptions无效配置、RaySummary仅搬运值，台账逐项定位 | 私有先删，受维护公开字段按ABI弃用；不误删其他类型同名iBeamWindow2/RadMax | 每字段真消费者/兼容复核，默认/显式设置数值及分析结果不变 |
| PG11 / P2 / 实际构造复现 | parameters.AttenUnit默认0(F)，ssp.AttenUnit默认5(W)；setter:167–169才同步、Default:239只写ssp | 合同确认唯一默认/有效单位来源，入口一次建立一致不变量；不在各算法重复修补 | 缺省与显式W/F、非零衰减夹具，水体/边界一致及冻结数值参考；当前未量化误差 |
| PG12 / P2候选 / 身份合同待定 | `ModelMain.cpp:81–110`未限制release.adapter=model，resolver可返回其他合法发布；包身份可缺，另聊在调整身份 | 先明确adapter是否限定宿主；若是仅加载边界校验，若否写清允许理由；不借旧期望强加包元数据 | 真实临时静态目录builtin/model身份选择、合法模型包兼容及中文错误；未判定已发生身份漏洞 |
| PG13 / P3 / 50个宽签名符号候选 | 原核ApplyContribution22参、InfluenceGeoCore21参、RayUpdate19参等，完整清单和逐参数台账见plugins.md | 按真实收益复用Ray2DPoint/RayID/InfluenceRayInfo等现有状态；纯数学/外部兼容可逐API保留例外，不统一塞参数袋 | 每API实现/调用者/数值回归完整；C++17、无新间接调用，不以参数下降替代正确性 |
| PG14 / P2 / 旧JSON导出静态确认 | `json_in_out.cpp:102–106`源深写Rz、`:219–225`C2D写alphaR、`:573–585`底形写ATI却发布空BTY | 修正确对应及guard计数，保留旧键名/单位；正式calculate未调用该导出 | 源深≠接收深、非恒定二维声速、不同顶/底形状roundtrip，不覆盖原输入快照 |
| PG15 / P2 / 旧SHD导出静态越界 | `bhc_interface.cpp:2406–2422`10字符plottype却write80字节，读出存储边界 | 先确认真实SHD固定宽度，再用足够且明确填充缓冲写确切长度；不凭80推断正确格式 | rectangular/irregular由参考读取器消费，头/长度正确、ASan无越界读 |
| PG16 / P3 / 冻结副本确认 | `PluginRuntime.cpp:157–160`options复制descriptor/policy到advertisement后长期只读后者 | 构造时移动或收窄长期options，保留真实服务依赖和唯一冻结广告 | 能力校验/登记读同一内容，移动后不再读原值，作者发布身份不变 |

### 基础设施、工具、配置与测试（SP01～SP13）

| 编号/优先级/证据 | 当前问题与代码证据 | 目标设计、完整整改及业务边界 | 验收条件 |
|---|---|---|---|
| SP01 / P2 / 无消费者确认 | `scripts/build/package.py:27–29/43–56/84`ElfInspection的ABI/NEEDED结果仅测试读，正式调用丢弃 | 删无消费返回结构及计算；保留ELF/架构/RPATH拒绝，不能把无消费结果叫ABI门禁 | 迁test_package_install:449–450；错误架构/截断/绝对RPATH和正式打包消费者 |
| SP02 / P3 / 无支持行为确认 | `watchdog.py:722/737`reset_failures=true仅拒绝，正式都省略，唯一true测试自证拒绝 | 删两个参数和死分支，保持仅显式restart清预算的政策 | enabled/时间窗口/control暂停/维护恢复不清耗尽锁存，正常restart仍生效 |
| SP03 / P2 / 内存mock复现 | `process_control.py:298–303`rollback首_replace/utime失败就跳过剩余配置恢复 | 逐项尽力回滚、聚合错误，保留失败记录，不谎报已恢复、不擅自启动角色 | 至少两文件反向首项失败仍尝试余项，原正文/权限/时间戳及再次收尾语义 |
| SP04 / P3 / 派生指标候选 | `FileStore.h:59`cleanupFailed恒等cpp:713的cleanupFailures>0，唯一读HttpGateway:254 | 内部删bool，在HTTP投影推导，线上cleanup_failed保留 | metrics/清理失败消费者通过；清理失败保留额度及停止准入机制不变 |
| SP05 / P2 / 元数据静态错误 | `cmake/DcpBuildMetadata.json.in:9`rpc_version写10，当前12；包传播未纠正，配置/docker说明亦漂移 | 版本唯一来源生成当前包元数据；同步现行配置/文档/包比较，不改历史迁移 | 正式包build RPC版本12，配置/读取/比较消费者一致 |
| SP06 / P2 / 测试夹具寿命风险 | `DirectDeliveryNode.h:181/193`借this但析构仅停入站；多个fixture/TaskStreamTest:317–332、DirectRelay:593–597等在WaitDrained失败后继续析构 | 禁新交付/停止来源后确认出站真实排空；失败安全保留活资源，共享streams不能任意全关 | 超时、阻塞ACK、迟到完成析构用例无UAF，排空失败不销毁活资源；未称生产已复现 |
| SP07 / P3 / 测试API/状态候选 | CloneRequest无调用、Definition仅return value、普通值clone冗余；ByteExecutor descriptor/fixture Channel无读；WriteModelInfo七参中name/version全部固定；ReadOnlyDb拥有裸指针可隐式复制；Runtime helper接BoundExecution却丢deadline | 删死入口/资源和固定参数，普通值直接copy；数据库用unique_ptr已有deleter表达独占；helper保留输入期限或收窄合同，不造bag。保留Payload真实拥有与必要转换 | 真实消费者迁移、缺省/非法ABI分支仍独立、准确期限可测试、无双close误用；不能削弱断言或恢复无界正文复制 |
| SP08 / P3 / 输入边界静态缺口 | 两RouteSelectionBenchmark ParsePositiveSize（:35/:27）stoull不查pos，可能接收负号/尾随字符 | 正十进制完整消费，拒绝0/负号/溢出/尾随；分配/登记前失败 | 合法采样/Reserve归还/checksum不变，非法CLI退出失败；无性能改善声明 |
| SP09 / P2 / 系统测试合同阻断确认 | `test/scripts/test_component_packages.py:202`仍断言RPC10、`:353`仍期望Schema8，正式为12/9 | 与SP05同步当前严格合同；不要删/放宽断言掩盖不一致 | 正式dcp_scripts_component_packages_test以当前包通过，选择非空；既有服务不被擅自停止 |
| SP10 / P2 / 测试失败控制流静态确认 | ComputeRuntimeTest:284–285/299–300/370–371在线程join前ASSERT失败可terminate；RegistrationSessionTest:327–337释放promise晚于等待它的async future析构可挂起；多个RPC helper无界get | 门闩释放、线程join、来源取消用作用域保障；等待不就绪后不得无界get，保留原失败信息。CaptureGate单独不能凭promise析构断言必挂 | 注入断言前失败/永不完成回调，测试有界失败退出，不terminate、不借悬空栈资源；正常尾部断言不弱化 |
| SP11 / P2 / 部分装配失败静态确认 | ExecutionOutcomeFlowTest:110首次Start断言失败，streams129才建但TearDown:215直接解引用；JobServiceTest:60→111的m_workers、TaskCoordinatorTest:47/58/59→77的m_tasks同类；ModelProcessTest:460先ASSERT才RAII接管sqlite诊断handle | 逐阶段安全幂等收尾，先接管可失败创建返回的资源，只释放已建立资源并按依赖逆序；不吞启动失败、不假设SetUp完整 | 在每个ASSERT/组件建立点前失败，TearDown无空指针/悬空回调/遗失handle，端口/线程/文件恢复，保留首个错误 |
| SP12 / P3 / 归档失败静态确认 | `docker/scripts/package.sh:5/7`直接docker save管道写最终gzip文件，pipefail失败仍留部分输出，下一次又因已存在拒绝 | 同目录临时归档，全部成功后原子rename；失败trap仅清本次临时文件，不覆盖已有目标 | docker save/gzip任一失败无最终部分包且可重试；原目标仍拒绝覆盖；不需启动既有业务服务 |
| SP13 / P2 / 测试合同静态缺口 | `test/FastAcoustic/integration/test_dcp_fast_acoustic_client.py:53–55`在HTTP请求线程断言路径/媒体类型/正文，异常只在线程输出；`:85`默认failure模式本就预期客户端失败，可能遮蔽请求错误 | 请求线程记录断言异常，主线程在每次run_client结束后重抛；保留并发计数及成功/失败两种真正预期，不仅看子进程退出码 | 故意错误path/media/body时主测试明确失败，包括failure模式；正确请求配坏响应仍验证既定边界；本轮未运行此反例 |

## 10. 整改批次、依赖和完成标准

以下为原批次依赖；外部copy边界修正后，当前DCP保留项及上游/撤销项以第11.12节为准。
以下排序以完整行为和风险为准，不按文件机械拆补丁；每组仍保留第9节独立验收。

| 批次 | 范围与依赖 | 必须同步的消费者/验证 | 完成标准 |
|---|---|---|---|
| R1 期限/完成权/来源政策 | CT02、PL01、PL06、ST01～03；先冻结共享期限和一次完成合同 | TaskRpcBinding、TaskCoordinator、NodeExecutionClient、TaskStream/DirectDelivery及正式NodeExecutionRpc；确定性竞争/沉默对端，按风险TSan | 原窗口不刷新/不双扣，一次通知与真实排空分开成立，准确实例政策不漏、不误摘 |
| R2 实例恢复/退役/释放权 | PL02～04、PL08、PL12；先定有界替换身份防护及恢复通知 | Directory/Catalog/Session/Service与旧预留消费者，受控时钟、A→B→迟到A、容量边界 | 恢复必须重建可信可调度事实，旧尾部正确归还且不影响新代，无无限缓存 |
| R3 当前数值前提与原核资源 | PG04/05/06/07/11及新增PG17；PG14/15按真实用途裁决删除 | FastAcousticLocal/正式插件、core/线程池、正式C++消费者；定向ASan/UBSan与冻结参考 | 轴/单位及材料来源明确，独占结果和失败收尾成立；无消费者危险旧JSON/SHD/复制接口删除，现行结果能力验证 |
| R4 文件/事务/部署/测试失败收尾 | PL05、PL07、SP03、SP06、SP10～13；按各自真正事务边界独立实施 | RuntimeDb、协调器提交、process_control、归档、借用this夹具、线程断言和部分装配；一次故障注入、迟到尾部 | 失败后下一合法操作成功；旧/新状态完整，未排空不销毁，测试有界失败、不掩盖首错 |
| R5 无消费者状态/API收窄 | CT01/03/04、PL09～11/14、ST04、PG01/02/03/08/10/16、SP01/02/04/07/08 | 各真实创建/读取/释放链和现有行为测试，公共API扩大消费者；先移测试再删旧生产入口 | 删除整条无用途机制，保留零正文/租约/真实进度/固定容量，不新增包装层，不假报性能收益 |
| R6 codec/版本/现行文档 | CT05/06、PL13、SP05/09，可随对应行为批次落地 | codec全枚举、protoc合同、正式包/Schema系统断言；现行README/配置 | 合法外部合同保持，未知值明确失败，包/配置/文档同当前版本 |
| R7 需收益或合同裁决的候选 | CT07、PG09/12/13及其他注明兼容的小项；PG12等身份合同定稿 | 真实外部源码/ABI消费者和作者需求；逐API收益/反例复核 | 给出实施或有证据保留理由；不把候选全部强制重构，不靠假想扩展保留抽象 |

每批交付更新本计划的状态、实际修改文件/兼容影响、非空测试选择、完整命令/退出码/日志与剩余事项。
只有实际修改、调用者迁移及相应行为验证完成才关闭整改条目；本轮的反例成立和审查覆盖不能代替它们。

## 11. 整改实施记录（2026-10-18起）

### 目标修订与授权

用户要求按计划实施全部整改，先完成5项P1，再依赖推进P2/P3；随后明确要求最优、最彻底的最终设计，
允许必要的不兼容。第9节原“最小完整整改及兼容边界”现改为目标设计输入，不作为限制改动规模或保留历史机制的理由。
以真实业务能力、单一事实来源、清晰合法状态、独占/共享所有权及真实资源退出验收；
可以调整类型、API、必要协议，删除过时入口、冗余状态、无价值兼容层，并迁移所有正式消费者。
现有C++17、数值物理含义与单位、安全资源预算继续遵守；不为增加改动量引入无职责抽象。

原审查coverage/ledger是7c0b9427加原工作区的冻结证据，实施后不再冒充当前符号覆盖。
实时逐项状态见 [remediation-status.json](reviews/design-audit-2026-10-18/remediation-status.json)。
本次修改前的源码摘要和既有改动清单保存在build/verification/design-remediation-2026-10-18。

### 当前批次

| 批次 | 当前范围 | 状态与验收 |
|---|---|---|
| P1优先 | CT02期限换算；PL01准备/取消完成权；PL02节点失租恢复；PL03旧插件身份隔离；ST01断流完成与失败政策；扩大验证新增ST05 | 已完成。正式消费者、确定性竞争、真实资源尾部、Debug/Release及相应ASan目标通过。 |
| 强关联收尾 | PL04/06/07、ST02/03/04 | 已完成。期限、恢复、提交和停止/拒绝流程分别按真实职责闭环，消费者迁移通过。 |
| 后续R3～R7 | 数值/资源、事务/工具失败、值与API收敛、codec/版本、旧外部API裁决，含PG17/SP14/SP15 | 已完成。剩余P2/P3均已实现并验收；计划内无未完成项，实际范围与边界见最终验收表。 |

本次实际结果在下表逐批追加；审查期反例日志、此前95项回归均不计为本次通过。

### 第一轮实现及定向验证

- CT02：Confirm/Claim/子握手共用显式起点的TightenTaskDeadline，消除双扣与无符号时长溢出；当前正验证真实RPC消费者。
- PL01：准备失败直接返回；子任务不再具有noop/临时完成槽，只有根拥有RootCompletion，发布后不再换装回调。
- PL02/03/04：恢复须重建可信可调度事实；当前端点身份和替换UUID隔离有界且不随Clear失效；退役信用单独到真实尾部归还。
- ST01：来源一次完成权先领取，失败政策锁外执行，裸关闭/主动取消/迟到握手共享相同事实，不提前执行输掉竞争的政策。

| 实际命令与范围 | 本轮结果 | 证据 |
|---|---|---|
| cmake --build build/debug --parallel 4 --target dcp_transport_execution_codec_test；./scripts/run_tests.py debug --suite transport --regex '^dcp_transport_execution_codec_test$' -- --parallel 1 | 最终1/1；含默认失败/显式空成功和期限零值、精度及超大值。首次新增Payload实值回归缺链接依赖，已在测试目标补dcp_task_runtime；不让codec值目标反向依赖存储 | ct02-value-build.log（首轮失败）、ct02-value-build-final.log、ct02-value-tests.log |
| 四目录目标构建后 ./scripts/run_tests.py debug --regex '^(dcp_platform_node_directory_test\|dcp_platform_execution_plugin_release_catalog_test\|dcp_platform_execution_plugin_service_test\|dcp_platform_execution_plugin_directory_test)$' -- --parallel 2 | 构建成功，首轮3/4。唯一RemovedEndpointCanBeReusedByDifferentPluginId发现已退出实例重复移除通知；保持断言，修内部身份隔离与一次事件边界后重验 | p1-directory-build.log、p1-directory-tests.log |

本节日志均在build/verification/design-remediation-2026-10-18；上述局部通过尚不关闭P1整批或相关消费链。

### 11.4 第一批复验结果与后续依赖（2026-10-18）

5 项 P1（CT02、PL01、PL02、PL03、ST01）已完成实现、正式调用链和定向/跨模块验证；同职责连带完成 CT01、PL04、PL06、ST02、ST03、ST04。这里的“通过”指以下实际执行范围，最终 Release/Sanitizer/全仓验收仍留在后续，不复用历史审查结论代替。

- `cmake --build build/debug --parallel 4 --target <本批目标>` 均成功；生产目标不为测试倒引入存储依赖，Codec 的实际 Payload 消费依赖只补在测试目标。
- `scripts/run_tests.py debug --regex '^(本批5个流/协调/授权目标)$' -- --parallel 2`：5/5 通过。
- 同入口四目录目标：4/4 通过。首轮 3/4 暴露的重复移除事件保留原断言修正；冻结身份接管/旧信用提交与对外一次通知分离。首轮失败日志保留。
- 同入口八个消费者目标（NodeExecutionService、OutcomeFlow、JobTaskDelivery、ExecutionLifecycle、CombinedLifecycle、WorkflowRuntime、PluginTaskDelivery、RuntimeRpc）：8/8 通过。
- `execution_codec_test`：1/1 通过，默认值/零字节与确定时钟边界覆盖。`verify.py tidy --mode debug src/transport/TaskInvocationClient.cpp` 返回成功，但提示级诊断将随 CT03/CT07 简化一起处理，不能称零告警。

全部原始输出位于 `build/verification/design-remediation-2026-10-18/`；逐项当前状态见同审查目录 `remediation-status.json`。原始 `findings.json`/覆盖台账是冻结审查基线，禁止把其旧哈希验证当修改后的全仓通过证据。

下一批按依赖并行实现、串行构建：①Job/执行服务的完成入口、异常提交和重复状态；②目录释放权与投影事务、脚本失败恢复；③声学内核真实网格/衰减单位/RAII及无消费者旧API删除；④合同codec、应用组合和HTTP消费精简。每批迁全部正式消费者，验证后再更新状态。

### 11.5 第二批当前证据（尚未最终收口）

- 目录事务/释放权与投影、合同/HTTP/应用组合、Job/Service旧状态及入口、插件/Model重复事实均已同步实现和消费者。逐项最终取舍记录在 remediation-status.json。
- 首轮数值/值规则共9目标：8/9通过；声学3目标、Codec、两流目标、RuntimeDb及NodeTypes通过。NodeDirectory两例为消费后令牌仍被旧测试读取、夹具实例2超发布1两处契约不一致，已修夹具且保留信用断言，待复验。三个逐分配失败原子提交回归通过。
- 声学首批支持稀疏/非均匀轴、单一衰减单位及RAII，删除65个无正式消费者的危险旧导出/getter接口和空基类。19原核TU+单测语法检查及3个正式目标通过；构造故障探针10个分配点回滚无泄漏。Cerveny近源首段发现额外边界，PG04继续修正，不能标全覆盖完成。
- 数学职责批前保存独立P2参考程序与12组B/C、Fill/Minimum/WKB、Coherent/Incoherent/SemiCoherent数值结果。后续重构必须与冻结程序比较既有正确工况；已知缺陷场景采用独立物理性质回归。
- 脚本202用例通过、性能探针58组输入通过。summary记录明确区分原始日志与逐命令摘要；未运行真实Docker、不作性能结论。组件包正式系统目标待最终产物。
- 测试支持按真实捕获尾部建立资源清理，有界等待失败明确使测试进程失败，不能继续销毁被借用fixture。部分SetUp/ASSERT提前返回的回归随本批新增；尚待全部消费者编译和执行。
- R2统一消费者首轮配置失败（版本package提取的CMake分号）、两轮旧NodeDispatchTarget构造漏迁、测试收口API误用均保留日志，修后重新构建；这些失败不计为通过。

实现继续推进，不逐项等待确认；下一步完成数学对象与测试夹具简化，统一Debug/Release消费者、脚本系统包、ASan/UBSan及最终清单差异验收。

### 11.6 扩大验证新增问题与优先处理

原审查54组保持为冻结基线。实施/扩大验证新增以下两组，当前总计56组；不以旧问题列表全部改过来宣称完成。

| ID | 级别 | 代码证据与问题 | 目标整改 | 验收条件 |
|---|---|---|---|---|
| ST05 | P1 | Source完整接收后先ObserveReceived再Complete；Relay先ObserveReceived/转发ACK再Report。回调门控时Cancel/Close可抢已接管结果；已有合法终态时下游关闭会按失联摘健康插件，结果确认无法收口 | 完整接管/有效ACK在外部观察前领取同一完成权；ACK转发失败不能回滚接管；合法终态的自然下游关闭保留最多50ms真实ACK入口，超时只确认超时，停止不刷新尾部 | PluginTaskDelivery新关闭节点回归严格成功一次；ExecutionInstance门控ACK+真实插件Stop、原成功确认/账本排空；无ACK有界排空不伪造接管；跨角色正常与失败消费者复验 |
| PG17 | P2 | 数学职责重构触达BuildReverbEvent：非HFM路径无条件读boundary.HS，短格式仅几何时可能读未初始化/错误段材料 | 统一halfspace/grain的准确segment/global来源；vacuum/rigid保持事件无材料，不读取无意义cp/cs/rho | 顶底×短长×边界类型×HFM/原事件哨值验证，数值参考不退化 |

68个非声学unit/integration目标全部编译，首轮64/68通过。失败揭示ST05及测试停止时过早关闭确认通道、锁外释放尚未完成就断言即时回收；均保留严格业务断言修正机制/观察事实。主动中转停止还需在有限发送尾部保留Stopping，否则上游仅见裸TransportFailure。相关3目标首次修正3/3通过，ST05完整链仍在复验。

### 11.7 最终设计收敛与验证门禁补漏

本轮不以兼容旧 C++ 声明为目的。PG05/06/09/14/15 的最终决定是删除无正式消费者的危险旧导出、空基类和空钩子，迁移所有当前消费者，保留现行计算能力；不再修补一套无人使用的旧 API。PG13 的 50 组宽接口按实际积分、贡献和接收搜索职责收口，并删除未读参数，没有统一参数袋或转发适配层。

SP14 / P2：scripts/verify.py 的原选择根及 header-filter 漏掉受维护 resources/fastaf/，19 个正式数值 TU 无法通过显式入口检查，--all 也未纳入。已将显式选择、全量枚举和头过滤统一到相同源码根，仍拒绝其他资源目录、生成文件及仓库外链接；增加范围正反例，执行真实 19 TU tidy。总数由 56 增至 57 组，冻结原 54 组审查结论不回写。

扩大验证的实际失败均保留：Debug 首轮 111/112，组件安装默认端口被现有服务占用；Release 首次构建发现测试故障注入的替换 delete 被 GCC 15 -O3 内联后误报分配不匹配，保持全部告警，用不内联的真实替换函数边界修正。首次隔离网络使用 root 用户映射，改变了权限负例与 systemctl 凭据，产生 5 个失败；最终隔离改为原 UID/GID 1000，配置 loopback 后清空全部 capabilities，权限拒绝与 systemctl 只读探针均已实际验证。没有停止已有服务，也不弱化原测试。

ST01/ST05 的最终复核另补：合法远端失败在阶段/元数据校验后同锁领取政策与完成责任；重复/迟到帧不得再次分类，回调期间取消只关闭通信。ACK 校验与原报告完成权同锁提交。Server 首次失败才设置有限尾部期限，重复 Cancel 不能刷新；合法终态后任何停止不能发送第二份终态。新门控和重复帧回归随最终快照验证。

### 11.8 声学职责批最终行为证据

PG04～PG11、PG13～PG15、PG17 的实现、当前消费者和必要边界已落地。最后静态修复/空钩子删除后，Debug/Release 整批中的声学核心、线程池、执行器均通过；ASan/UBSan/泄漏开启的 16 目标首轮中，声学三目标全部通过。整批仍有通信/故障注入测试问题，不能称 16/16。

最终 Debug 串行参考程序对两组独立冻结输入重新执行：12+36=48 组 BTL1 头和正文逐字节一致，所有 TL 有限、最大绝对差 0（final-numeric-comparison.json）。近源首段、稀疏非均匀轴、非零衰减单位、32 种边界材料来源、相干/非相干贡献公式和真实 EigenArrivals 另由物理性质回归验证。它不是任意数学输入的正确性证明，也不是性能测量。

19 TU tidy 首轮的 8 个阻断已针对性修正：死存储、枚举遗漏和未实现空模型处理，未压制检查；受影响四 TU 与末次 bhc TU 复验均通过。新/变数学实体逐项复核为 final-math-ledger.jsonl 与 final-math.md；原冻结审查清单继续保留。

### 11.9 最终全域 API 参数门禁

最终清单按真实声明形参分组，发现唯一剩余超过5参的自有 API：examples/FastAcoustic/DcpFastAcoustic 的旧7参外部适配签名。两个字符串占位在实现中无名且未读，初审按外部兼容候选保留；用户已明确允许必要不兼容，本轮直接删除并迁全部本仓消费者和文档，不加重载。登记 SP15 / P3，总计58组（原54组及新增ST05、PG17、SP14、SP15）。验收为独立脚本消费者实际编译、HTTP合同与三拓扑、全域最终AST无自有>5参数 API；不改范围外正式Global。

### 11.10 最终集成复验的测试前提修正

最终 Debug 全112与 ASan17 的唯一失败均来自新增测试把物理 executor.Cancel 当成 Relay 已处理 on_closed，在仍门控同一 Endpoint 的 on_received 时期待确认尾部结束。本地 brpc 实现的 Stream::Consume/_consumer_queue 串行执行接收与关闭，原前提不成立。

生产实现保持冻结，只把该例改为 Source.resultReceived 门控，让 Relay 能实际处理下游关闭，验证首次50ms确认尾部、本地原Unavailable、政策仅一次、relayReceipt=0，放开Source后原Unavailable只交付一次。Debug 受影响目标已实际1/1通过；其余111目标对应同一最终生产源码的全量通过继续有效，最终按全量加受影响增量记证，不为单个测试前提修正重跑未受影响目标。最终ASan17整体17/17通过；Release全量同为111/112，同一测试前提修正后受影响目标1/1通过。不存在删除来源断言或单纯延长500ms的改法。


### 11.11 撤回前的验收历史（已被第11.12节替代）

> 本节对应撤回外部内核修改之前的源码，不能证明当前58项全完成、当前数学修复或最终AST覆盖。

最终58项全部完成：原54组加ST05/P1、PG17/P2、SP14/P2、SP15/P3，合计6项P1、30项P2、22项P3。
逐项问题、优先级、最终实现入口、方案和验收条件已回填[最终验收表](reviews/design-audit-2026-10-18/remediation-results.md)；
[结构化状态](reviews/design-audit-2026-10-18/remediation-status.json)为每项保存原问题、当前文件/行/摘要、
真实消费者、ASan交集和通过结论，remaining为空。原finding/coverage/ledger继续保持审查快照含义。

SP13最终追加6个真实HTTP错误请求反例：path/media/body分别在failure/success模式下使主unittest明确失败，客户端刻意退出0仍无法掩盖；补充证据为sp13-error-propagation.json。

最终设计删除无用途状态/宽参数/危险旧导出和重复事实，保留真实业务能力。Job根完成实体由真实调用链共同持有，
一次通知与真实退出分别成立；节点/插件代次恢复及有界隔离、元数据RPC独占资源、事务异常回滚和流接管/失败政策均有实际消费者证据。
数学宽接口按RayTrace、RayInfluence、ReceiverEigenSearch的真实职责收口，无参数袋或只转发新层；
没有为保留历史实现添加不必要的抽象、依赖或状态。具体改善和反例见[最终设计复核](reviews/design-audit-2026-10-18/final-design-diff.md)。

| 实际命令/验证范围 | 结果 | 当前证据（build/verification/design-remediation-2026-10-18下） |
|---|---|---|
| 构建入口完成配置后，`cmake --build build/{debug,release} --parallel 4 --target <CTest目录的实际消费者>`；`scripts/run_tests.py {debug,release} --suite all -- --parallel 2` | 两配置完整112目标均执行，分别111/112；唯一新增测试错误前提修正后各重编译/补测1/1。最终各112个唯一目标通过，不能写成一次完整112/112运行；生产与脚本SHA均未变化 | debug/release-complete-{build,tests}.log、*-complete-result.json、*-direct-final-{build,tests}.log |
| `cmake --build build/fast-acoustic-asan --parallel 2 --target <17个风险目标>`；`ctest --test-dir build/fast-acoustic-asan --output-on-failure --parallel 2 -R <17目标精确正则>` | 最终整体17/17，34.27秒，源码无漂移；启用ASan/UBSan及泄漏检查，沿用既有精准brpc LSan抑制 | asan-complete-{build,tests}.log、asan-complete-result.json；其中保存完整argv/env/目标 |
| 正式组件包系统目标，两配置全量均实际运行 | 包生成、安装、错误回滚、角色、计算、升级和卸载通过。旧发布元数据冲突负例仍严格拒绝且不改DB/文件，再以独立新版本验证正例 | debug/release-complete-tests.log中的dcp_scripts_component_packages_test |
| 最终Debug正式数值程序与独立冻结P2原程序，48组相同输入 | BTL1头及正文逐字节一致，最大绝对误差0；稀疏/近源、非零W/F衰减、32材料组合及实际Eigen搜索另有缺陷回归 | final-numeric-comparison.json、numeric-oracle-final/comparison.json、support-math-final/comparison.json |
| 独立外部消费者入口，重编译只读Global桥、5参DCP示例及两C++客户端 | 协议9/9、combined/control_execution各13场景，退出0；正式Global未修改 | sp15-external-final.json/.log，记录完整argv |
| `scripts/verify.py format <142个本轮C++文件>`，末次测试文件额外单独复核；相关生产TU和19个数学TU tidy | 格式通过；tidy阻断修复后受影响单元复验通过，提示保留，无新增屏蔽；SP14验证入口选择正负例通过 | final-all-format.log、final-direct-format.json、*-tidy.log；数学详见../fastaf-remediation/math-final-validation.json |
| `python3 scripts/ci/check-target-dependencies.py --build-dir build/debug`及release | 两配置通过，未把值目标重新链接传输实现 | final-dependency-guards.json、final-*-dependency-guard.log |
| 最终全域AST及SHA对账；43个Python文件AST参数核验；两benchmark实际CLI探针 | 183真实配置解析0错误，342文件及22,121符号完整映射，2,610自有API/658有参lambda无>5参数；Python0超限；CLI58/58 | docs/reviews下final-coverage.json/final-cpp-source-manifest.jsonl；final-python-parameter-check.json、support-benchmark-probe.json |

全量及外部HTTP系统验证使用独立网络、映射原UID/GID，启用loopback后撤销额外capabilities，
保留原用户权限测试语义且不触碰用户已运行的默认端口服务。未把早期端口冲突、root权限绕过或错误测试门控记为通过；
所有中间失败日志保留。最终聚合及源摘要核验见`final-validation.json`，原始每次退出码未改写。

最终C++复核重新读取当前实现：342文件（341真实TU/头闭包及1纯宏头）、183配置、22,121符号全部有具体裁决；
原逐项合同保持12,618条、本轮裁决1,390条、生成支持8,113条，未映射/未知ID/缺配置为0。
稳定声明不等同实现相等，行为结论仍以本表和逐项消费者验证为准。

未覆盖边界为其它条件编译/aarch64、全仓TSan、未重新插桩的Conan依赖、真实Docker和生产部署、全部数学输入及性能测量；
本轮不据此声称零未知缺陷或性能提升。58项计划内无未完成项。保留初始用户改动，不提交、不推送、不部署。

### 11.12 外部copy范围修正与当前交付

用户指出resources/fastaf只是外部copy，尽量不改内部实现；本轮不再将复制源码当DCP自有内核。
对照audited-source-baseline逐文件确认初始内容等于HEAD后，恢复全部45个资源改动，以及FastAcousticTest.cpp、
verify.py和test_verify.py这3个内核专属配套改动，总计48文件；未覆盖用户已有差异。
撤回前补丁及逐文件SHA保留于build/verification/design-remediation-2026-10-18/external-copy-boundary/，不属于正式提交源码。

PG04～PG11、PG13～PG15、PG17共12项转外部上游候选，本轮不实施。
SP14的“受维护数值源码漏检”前提撤销，保留默认验证边界；不是已修复项。
其余45项DCP自身整改独立保留；正式插件和reference只调用原有FastAcousticLocal，无新内核API依赖。
五参HTTP示例、元数据RPC、生命周期/租约/事务及工具整改均不需要修改外部copy。

当前范围和逐项状态见[边界修正](reviews/design-audit-2026-10-18/external-copy-boundary.md)及
[验收结果](reviews/design-audit-2026-10-18/remediation-results.md)。
旧final-coverage/final-symbol-map、19数学TU tidy及48数值对照均作为撤回前历史快照保留；
不再声称当前外部源码满足自有API最多5参数，或原数值修复已完成。
恢复后重新构建正式声学消费者，Debug/Release各完整112/112、ASan/UBSan整体17/17通过；执行前后源码无漂移。
实际命令、目标、环境及日志见external-copy-boundary/{debug,release,asan}-complete-result.json。
未覆盖全仓TSan、其它条件编译/aarch64、未重新插桩Conan依赖、真实Docker/生产部署和性能测量；旧数学oracle不用于当前恢复版证明。


| 当前边界的实际验证 | 结果 | 证据（external-copy-boundary目录） |
|---|---|---|
| 按CTest目录构建全部消费者；在原UID/独立网络中运行scripts/run_tests.py debug --suite all -- --parallel 2 | Debug完整112/112，源SHA无漂移 | debug-complete-result.json、debug-complete-{build,tests}.log |
| 同样构建Release并运行scripts/run_tests.py release --suite all -- --parallel 2 | Release完整112/112，源SHA无漂移 | release-complete-result.json、release-complete-{build,tests}.log |
| 重建17风险目标，ctest --test-dir build/fast-acoustic-asan --output-on-failure --parallel 2 -R 精确17目标 | ASan/UBSan整体17/17，源SHA无漂移 | asan-complete-result.json及其完整argv/env |
| scripts/verify.py format 本轮98份DCP C++文件；check-target-dependencies.py分别检查debug/release | 全部通过，外部copy未纳入格式扩域 | gates.json、format-selection.json、format.log、*-dependency-guard.log |
| 剥离既有身份解析/注释/格式差异的拟提交源码快照，以真实编译参数-fsyntax-only检查5个关键TU | ModelMain、FastAcousticMain、PluginIdentityResolver、NodeExecutionService、TaskCoordinator均通过；该检查不冒充完整运行测试 | commit-snapshot-syntax.json |

当前Git范围仅包含45项DCP实现和对应测试、文档；resources/fastaf无差异。既有身份解析函数化、ExecutionAdmission注释、
ExecutionCall格式和旧架构报告不纳入。4个混合文件按初始SHA恢复的基线剥离既有差异后精确暂存；工作区原内容保留。
