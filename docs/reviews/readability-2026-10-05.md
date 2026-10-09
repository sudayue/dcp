# DCP 代码可理解性审查：问题样例、系统关系与整改验收（2026-10-05）

## 2026-10-09：全模块胶水代码与值语义整改

### 后续修正：成组赋值与局部结构

用户指出首轮遗漏了赋值简化，枚举展开和局部作用域也没有充分达到简洁易懂的目标。
本次收紧为现有职责内的直接修改：Job 任务整体清空、已校验广告移动到最终对象、请求选择只保存一份、
短完整值整体初始化、内联结果保留原 outcome，以及准备过程维护同一个 PreparedSection。
枚举由八个展开的 switch 收缩为显式配对表和一个局部查找，仍不依赖枚举编号。
输入校验先计算具名源点水深，去掉实参内长 lambda；RPC 回复辅助类型限定在实现文件，测试匿名域统一。
加载选项明确先捕获再移动，保留必要的锁、事务、回调和析构作用域。

新增回归验证任务捕获释放先于窗口归还、内联阈值保留完整成功值、准备装配失败不交付半成品。
本次 Debug/Release 各 22 个相关目标与 10 个 ASan/UBSan 通过，最后纯表达修正的 4 个 Debug 消费者复验通过；
19 个文件格式和 16 个编译单元定向静态检查/必要尾修复验通过。
本次是对先前改动的局部收敛，未重复全量矩阵；具体证据见 docs/verification.md 的最新章节。

### 首轮范围与验收

基点 `b9dbfbf7`。目标是逐模块检查重复字段比较、无必要转换/转接、冗余参数复制和不可能的失败分支，
将完整值比较收回有实际消费者的领域类型，降低调用方维护规则和顺序的成本。
非目标：改变 HTTP/RPC/插件 ABI、科学公式或累积顺序、资源预算、并发权威及生命周期合同；
不为缩短代码引入含混的布尔/算术运算符、通用转换框架或额外抽象层。

阶段与依赖：

1. contracts 建立执行发布、执行选择和完整实例广告的 `==/!=`；明确部分匹配与完整相等的不同含义。
2. platform 六个子域、plugins 三个子域、modules 环境/声学各职责及 infra/tools 分别审查和整改消费者；
   领域内部类型留在所属模块，纯值不引入同步或协议依赖。
3. 冻结实现后统一格式、编译、消费者和系统验证，核对文档与完整调用链。

验收要求：完整身份字段和列表顺序保持，授权/迟到实例/边界失败仍被拒绝；科学值按原精确比较，
物理容差保留显式规则。修改实现、调用者和必要回归同步完成；Debug/Release 和依赖门禁覆盖公共接口
消费者，生命周期与资源风险补充相应 Sanitizer。实际命令、结果和范围已写入
[验证记录](../verification.md#2026-10-09全模块胶水代码与值语义整改)。
当前阶段：各域整改和候选审查完成，Debug/Release 各 105 项完整测试、21 项 ASan/UBSan、两配置依赖、
59 文件格式及 45 个不同编译单元的静态检查/必要修复复验通过。两个旧测试等待竞争与新增测试的 Release
初始化告警已修复，原始失败证据保留；本轮范围内无剩余实现或阻断检查。用户数据及离线缓存保留，
本轮未自动提交。

### 逐模块覆盖与整改

`build/verification/glue-review-20261009/inventory.json` 枚举 247 个生产手写 `.h/.cpp` 文件及摘要。
所有文件均纳入职责与比较/转换/转接候选扫描，再按接口、消费者、状态与资源链分层细读；
这不等同于全部源码逐行形式验证，也不重新证明全部科学公式。审查没有要求每个文件都产生改动。

| 子域 | 生产 C++ 文件 | 整改或明确保留的规则 |
|---|---:|---|
| contracts | 11 | ExecutionTarget、PluginSelection、PluginInstanceAdvertisement 的完整相等集中维护；补 PayloadSchema、TaskScope、DataReference 的不等消费者。部分发布/容量匹配保留命名规则。 |
| infra/config | 2 | Get/GetOr/Fill 共用转换，路径只查找一次；缺失/null 默认值与类型错误语义保留。 |
| infra/data | 14 | 引用验证使用完整值不等；发布、来源、读取、摘要与文件容量有不同所有权，保持独立。 |
| infra/protocol | 10 | scope/schema 直接用不等；删除构造已拒绝未知目的地后的死分支。Proto 到业务值的显式转换、完整借用与信任边界校验保留。 |
| infra/identity、net、json、log | 8 | 保留 UUID 规范化、端点/白名单、无建树 JSON 与日志窄能力；解析/格式化是必要边界，无实际完整值比较消费者，不增加运算符。 |
| platform/application | 5 | 角色能力规则收回 PlatformOptions；Config 直接依赖所属头。整代装配、回滚和本地/远端端口保留。 |
| platform/job | 22 | 根/子任务、依赖发布和操作使用值比较；NodeExecutionClient 生产失败驱逐复用已被迟到回调测试覆盖的入口。回执跨类型匹配和进度可见变化继续显式表达。 |
| platform/node | 20 | 完整实例广告和实例列表用整值/容器比较。会话代次、租约与节点归属保留。 |
| platform/execution | 23 | 冻结选择整体比较；重复冻结登记规则只维护一处，明确排除心跳和在途计数。scope 复核和阻塞后再次授权保留。 |
| platform/api | 5 | 保留 HTTP 外部校验、能力键聚合和下载租约，聚合不是完整描述相等。 |
| platform/projection | 5 | 保留有序完整快照、SQLite 事务和后台重试；目录确认不承诺投影已提交。 |
| plugins/framework | 35 | typed Call 复用已有完整失败映射；Tracker 完成只校验一次 scope。作者接口、执行、登记、宿主与 RPC 各自的资源/失败职责保留。 |
| plugins/acoustic | 7 | 回执发布身份直接比较 ExecutionTarget，操作/实例、物理结果和冻结数据复核独立保留。 |
| plugins/model | 7 | 同步加载借用 ModelPackage，执行器继续拥有动态库与冻结上限；两种算法 ABI 桥接保留。 |
| modules/environment | 8 | 保留元数据缓存键的字段子集、文件身份和读取前后复核；不能替换为 DatasetSelection 全值相等。 |
| modules/acoustic 合同/计划/合成 | 23 | 来源、准备记录、阵列/求解配置及任务关联 5 类整值比较；配对核对在移动场数组之前。保留量化与物理轴规则。 |
| modules/acoustic Preparation | 7 | 冻结身份、预算和读取已归准备对象，跨领域装配保留明确单位与布局。 |
| modules/acoustic codec | 8 | 保留 v1 编号、线格式预扫描、容量和流式编码；测试直接断言完整往返值。 |
| modules/acoustic SectionSolve 适配 | 5 | 累积接口返回 void，删除不可能的 optional 失败；枚举通过 8 份显式配对表与一个局部查找表达对应关系，吸收映射共用。 |
| modules/acoustic Engine | 21 | 保留原核容差、复杂数/精度、射线贡献、线程及累积顺序；数学近似不放入 operator==。 |
| tools/plugin_probe | 1 | 只读 RPC 与 JSON 运维展示为必要协议转换，不引入调度或通用运算符。 |

相关消费者覆盖 contracts/infra 测试、36 个 Platform 测试/程序/脚本和 2 个性能程序、插件源/测试共
78 个手写文件，以及领域侧 14 个 C++ 测试、2 个 Python 脚本和 6 个冻结模板。
构建/部署入口另核对统一 CMake/Proto 注册和显式 exec 包装；薄包装维持公开启动路径、参数与退出码，
没有另一套状态或业务实现。协议文件、数据库 Schema、固定数值及二进制夹具未改。

## 2026-10-05 历史审查

> 状态：全仓范围检索、关键路径细读及第二轮完整行为追踪。不是全部源码逐行审查的完成证明。
> 首轮 20 项已补充为 25 项；数量只是本次记录，全部关闭也不能作为全项目可理解性的验收条件。

## 结论与问题性质

DCP 当前最值得改进的是**业务含义、合法状态与资源协议的表达**：部分接口让读者根据 bool/optional/空值
猜结果，部分对象让调用者维护内部顺序，同一规则有多处维护点，部分名字和注释与实际含义不同。
这比“函数长”“注释少”更能解释为什么一段代码看起来规整，读起来仍然费力。

这些模式可能出现在逐任务生成或逐补丁扩展的代码中，也会出现在人写的代码中。本审查没有对作者身份进行
归因，不证明“AI 代码普遍比人写的难懂”。声学 Engine 有明确原实现来源，不能把其数学复杂度归因为 AI。

从本项目可以推导的机制是：如果开发只验收局部任务完成，而没有持续维护统一领域模型，新增分支、包装和
校验可以分别看似合理，但组合后读者必须自己恢复全局关系；如果重构只追求短函数，又会把一个责任拆成多次
跳转；如果错误处理不断补旗标而没有显式状态协议，则防御代码越多，合法状态越难辨认。这是基于本次样例的
设计分析，不是对生成模型能力或作者来源的实证结论。

审查发现分两轴记录：可理解性/现行标准，以及当前架构合同。下列 25 项是具体可执行的候选，并不表示列尽
全部问题。P1 表示优先验证的生命周期风险，P2 表示优先处理的维护或门禁问题，P3 表示适合相关修改时改善的
问题；级别不代表已经复现的生产故障。CI 规则失败已实际复验；R21 在纯 JobTable 状态层复现了继续执行事实
丢失，Registry 的完整并发交错仍未运行复现；R01 生命周期风险只做了源码推理。

**不能把这份报告当作“按清单修完即结束”的承诺。**首轮以局部反模式组织内容，容易让人误以为问题只在
这些位置。补充追踪表明，局部表达问题与跨模块知识分散会相互放大；必须同时审查完整行为、规则变化传播、
文档与实现的一致性，并把实际未覆盖范围留在结论中。日常标准接入文件也只完成了入口，尚未证明它在后续
开发与审查中有效执行。

## 源码快照、范围与方法

- 分支：`v1.0.0`；源码快照：`9b3aa699f79fc8104990c454e6fdf7ff573f3805`。
- 开始时已跟踪文件干净；未跟踪 `data/` 及三个离线依赖归档保留。以 WSL Git 状态为准，Windows Git 对
  UNC 权限和 sequencer 的结果不能替代它。
- 从 `git ls-files -z` 枚举 `.cpp/.h/.cc/.cxx/.hpp/.py/.sh/.cmake/.proto/.sql`、`CMakeLists.txt` 和 `dcpctl`，
  排除 `.offline-env/cache/`：共 371 文件、53,154 物理行，含空行和注释。
- 源码清单及 SHA-256 保存在本地 `build/verification/readability-20261005/inventory.json`。
  这是可核对的范围证据，不是逐行正确性证明。无后缀入口、CMake 模板、CI/YAML 与文档另作相关读取。
- 对全项目做目录/接口/模式检索，细读关键业务调用链、状态对象、资源释放和相关测试。
  本次不是每个文件逐行形式验证，也不是全量功能、安全或数值正确性审计。
- 规范依据是审查开始时的 `AGENTS.md`、模块 README、`docs/architecture.md`、`.clang-tidy` 与
  `docs/verification.md`。本轮新增标准用于落实建议，不能反过来当作旧代码已经违反的新要求。

| 枚举区域 | 文件 | 物理行 | 实际审查重点 |
|---|---:|---:|---|
| `src/` | 201 | 25,532 | 平台调度/回调、插件生命周期、环境、声学、SDK |
| `include/` | 9 | 447 | 全部公开 SDK 头与配置合同 |
| `test/` | 106 | 22,319 | 全部主要模块测试名称/结构检索，相关回归定向细读 |
| `scripts/` | 27 | 3,035 | 构建、测试选择、验证、安装、进程控制与架构门禁 |
| `docker/` | 8 | 429 | 正式交付入口、Model 包检查与对应脚本测试 |
| `conan/` 与根 conanfile | 5 | 434 | 依赖声明、本地 recipe 与构建适配 |
| 根 CMake 与 `cmake/` | 4 | 322 | 目标边界、安装、依赖、告警；另读手写模板 |
| `resources/` | 6 | 274 | 静态库 schema/迁移与平台状态边界 |
| `.offline-env/` | 3 | 317 | 已跟踪离线入口；不审第三方 cache 内容 |
| `examples/` | 2 | 45 | 公开 SDK 消费方式 |

## 系统层面的理解成本：局部问题背后是什么

以下是跨文件关系分析，不是又一组独立故障数量。R 编号保留具体证据、改法及行为验证；本节说明为什么
即使逐项修改，仍须重新检查整条行为。现行架构已经说明许多合同，问题不等于“项目没有设计”，而是一些
接口尚未承担调用者所需的全部解释责任，一些规则的维护范围仍要靠读者恢复。

### S01：同名阶段不代表同一业务事实

Job 链路：HTTP 读取 → JobService 接纳 → Executor 领取派发窗口 → Worker 选择 → Plugin 选择 →
执行回包 → Registry 终态 → 文件租约。插件链路：Main → Host → Runtime/RPC → 注册维护 →
Worker 目录 → 实际执行/通知 → 停止排空 → 进程退出保障。

| 读者看到的词 | 当前实际承诺 | 不能据此直接推断的事实 | 维护位置 |
|---|---|---|---|
| HTTP 202 / queued | 已预留输出与元数据，并被本地队列接纳 | 已获得 Worker/Plugin 槽，算法已执行 | [JobService.cpp](../../src/platform/master/Job/JobService.cpp#L185) 185–253 |
| Job running | 已进入派发；HTTP 也将 Publishing 显示为 running | 算法已开始或仍在运行 | [JobService.cpp](../../src/platform/master/Job/JobService.cpp#L225) 225–239；[HttpGateway.cpp](../../src/platform/master/Http/HttpGateway.cpp#L100) 100–113 |
| PluginHost Start 成功 | 实现、Runtime、监听及可选注册维护建立 | Worker 已接受登记、目前仍有租约 | [PluginHostApp.cpp](../../src/platform/plugin/App/PluginHostApp.cpp#L145) 145–150 |
| RegistrationSession 已运行 | 首次登记已尝试，维护线程已启动 | 首次登记成功、Worker 此刻允许选择 | [RegistrationSession.h](../../src/platform/plugin/Runtime/RegistrationSession.h#L45) 45–49 |
| 调用者收到完成/timeout 回包 | 本层完成权交付，调用者结束等待 | 算法真实退出、全部执行资源可释放 | [PluginRuntime.cpp](../../src/platform/plugin/Runtime/PluginRuntime.cpp#L479) 479–520 |
| Job 成功结果过期 | 禁止新的获取 | 已有下载中断、文件额度已归还 | [JobRegistry.cpp](../../src/platform/master/Job/JobRegistry.cpp#L195) 195–220；[JobResultStore.cpp](../../src/platform/master/Job/JobResultStore.cpp#L98) 98–118 |

这些事实不同是架构所需。把它们统一为一个 `ready` 或一个大状态枚举，会隐藏差异并制造错误推断。
R21 正是用“是否 Running”推断独立执行事实的反例。

**优化方向：**在各自已有接口中说明成功/停止返回所承诺的事实，在模块 README 维护简短事件表，指出远端
权威与本地观测的区别。Host 的 `Start/Status` 公共合同尤其需要补足：RegistrationSession 已说明初次
登记可失败后重试，外层 Host 调用者仍需反查才能知道。登记丢失会转入重登记，并不直接停止 Runtime。
不为文档表格新增生产状态、不用运维投影代替实时目录。

### S02：资源所有权分层合理，但接口不应把内部操作顺序交给调用者

超时路径的关键所有权链如下。每个对象有真实职责，不能仅因为存在转发就删掉它。

| 资源/责任 | 实际持有者 | 解除条件 |
|---|---|---|
| 客户端 Channel 引用、Controller、request/response 与完成权 | WorkerClient/PluginClient 的请求状态 | 覆盖本跳真正完成及发起尾部 |
| 服务端回包完成权与框架 Controller/response 的借用 | Plugin RPC 的 Reply 接管完成权；Controller/response 仍由框架拥有 | 回包交付结束前借用持续有效；Reply 不拥有 Channel |
| Worker 接收 Permit、PluginReservation | TaskService 的 Call | 上游捕获及发起尾部退出后，先释放实例预留，再归还 Permit |
| 本次请求与运行槽 | Run/Runtime | 算法返回且相关完成尾部退出后归还槽位；timeout 通知不能提前归还 |
| Executor 与 Model 动态库 | Runtime Impl → ModelExecutor → ModelLibrary | 最后 Impl 所有者释放时销毁；所有实际执行/通知尾部必须结束，单次 timeout 不提前卸载 |
| Master 派发在途窗口 | JobExecutor 的 Flight；成功写入队列保存完成权 | RPC/结果写入和完成闭包尾部结束 |
| 结果文件及物理额度 | JobResultStore 的共享受管资源；下载 lease | 逻辑释放后最后使用者退出 |

代码锚点：[TaskService.cpp](../../src/platform/worker/Task/TaskService.cpp#L75) 75–79；
[PluginRuntimeRpc.cpp](../../src/platform/plugin/Rpc/PluginRuntimeRpc.cpp#L149) 149–158；
[PluginRuntime.cpp](../../src/platform/plugin/Runtime/PluginRuntime.cpp#L275) 275–281、329–388、438–449；
[JobExecutor.cpp](../../src/platform/master/Job/JobExecutor.cpp#L46) 46–52。

**可减少的负担一：**R02 中一次通知要按“领取完成权 → 取结果 → 锁外交付 → 标记交付返回”组装，调用者
仍参与维护 Run 的协议。改法应让所属对象交付完整通知值并维护内部事件，保持算法与通知独立生命周期。

**可减少的负担二：**[HttpGateway::ReadResult](../../src/platform/master/Http/HttpGateway.cpp#L451)
451–494 先 `GetJob` 再 `GetResult`，用前者的冻结 schema/发布/实例字段和后者的 lease 拼下载。
Registry 的第二次读取已经重新检查状态/过期，网关也处理 404/409/410/503/500；这不是已证实的双读竞态。
理解成本在于 HTTP 适配者必须知道哪些字段冻结、哪次读取决定资格。可由现有 Registry 一次返回租约和
对应有限下载元数据/失败状态，网关只做序列化；实际打开与文件身份验证继续留在下载使用期。

**可减少的负担三：**两个具体 Main 都必须把 `HostProcessExitGuard` 挂在 Start 前，随后 Run、Stop，未排空
则失败退出。见 [ModelMain.cpp](../../src/plugins/External/Model/ModelMain.cpp#L230) 230–248 和
[AcousticTlMain.cpp](../../src/plugins/Builtin/acoustic_tl/AcousticTlMain.cpp#L188) 188–200。
可评估由现有进程辅助位置承接这段真实共用程序，具体加载/摘要/声学配置仍由各入口维护。
组件 Stop 的“未排空但继续保活”与正式进程失败退出是不同政策，不能把 `_Exit` 放入可嵌入 Runtime。

### S03：同一项变更的知识分布，比重复行数更值得审查

把一个修改任务在纸面上走通，就能发现靠简单模式检索找不到的负担。以下变化地图来自当前源码；这是
维护分析，没有执行这些功能变更，也不把全部涉及位置判为多余。

| 修改任务 | 同一规则的维护入口或候选 | 必须保留的适配/决策位置 | 当前额外负担 |
|---|---|---|---|
| 修改 RPC 超时分类 | 两跳 Client 的 brpc 分类，见 R06 | PluginService 只失效对应插件；JobService 决定 Worker 下线；Codec 传字段；Registry 竞争终态；HTTP/SDK 显示事实 | 需区分错误码、失效范围与仍可能执行，R21 暴露交接遗漏 |
| 增加求解参数 | SolverParameters/InputContract 的物理合同 | Proto/Codec 编解码；引擎适配；回执匹配；公开消费者 | SDK 另写完整参数比较，漏加字段可能静默减弱回执校验，见 R23 |
| 调整网格生成规则 | SDK 接收网格推导，见 R24 | 前置保守预算、实际断面深度、InputContract 实际轴、Codec 形状检查、回执关联 | 两处相同 floor 推导各自维护，深度含义却不同，不能全部合并 |
| 修改环境错误政策 | SDK 准备边界的映射矩阵，见 R22 | Environment 保留自身错误；Preparation 转入本域；Calculate 对外返回 | 初始化把全部 Inspect 错误压成 DataError，容量事实因阶段丢失 |
| 演进声学 schema | Proto + 本版 Codec 预检额度合同，见 R25 | 输入/结果写读转换、独立数值合同和版本兼容测试 | 字段名称、descriptor 下标及固定计数表形成额外隐含合同 |
| 修改支持的交付组件 | CMake 组件声明与发布格式政策 | 包生成、安装白名单、CLI 拼写与实际资产验证 | `DcpInstall.cmake`、`package.py`、`component_manager.py` 各列五组件，需明确哪些集合必须一致 |

错误链的必要转换示例：[PluginService.cpp](../../src/platform/worker/Plugin/PluginService.cpp#L139)
139–155 把插件传输失败转换成上游 Unavailable，同时保留 `ExecutionMayContinue`。它避免 Master 把仍健康的
Worker 下线；为了“全仓一种错误”删掉这一转换会破坏职责。应统一实际同义的规则，明确不同边界负责的决定。

组件支持集当前一致，没有确认不一致缺陷。不要为一次集合维护立即引入打包框架；相关改动先明确政策，
再选择从既有构建元数据生成共享描述，或在现有交付测试核对必须一致的集合。独立安装输入校验仍需保留。

### S04：文档、测试和门禁只能证明各自覆盖的事情

现有测试有真正的纵向正例：
[ExecutionOutcomeFlowTest.cpp](../../test/master/integration/ExecutionOutcomeFlowTest.cpp#L175) 175–215
同时验证错误、继续执行事实、插件目录和 Worker 登记，超越了只验证一个错误码。
但“Running 超时”和“成功文件 Publishing 超时”分别有测试，仍没有涵盖 R21 的失败完成交错。
R23 的回执篡改测试覆盖 stepM/phaseSign，也不能代表全部有效参数字段已经被消费者约束。

格式、复杂度提示、覆盖率与单元测试通过都不能回答“读者是否知道规则归谁维护”。R20 又说明门禁本身
可以与产品合同冲突。标准文档必须落实到一次具体设计/审查：解释完整行为，检查规则变化地图，再用真实
行为测试核对这些解释。新标准文件存在、问题数量减少、没有新的 tidy 提示，均不能单独作为整体完成证据。

## A 轴：可理解性与日常标准

### R01 · P1：PluginService 的状态与线程资源缺少共同生命周期边界

位置：[PluginService.cpp](../../src/platform/worker/Plugin/PluginService.cpp#L55) 55–85；
[PluginService.h](../../src/platform/worker/Plugin/PluginService.h#L63) 63–64、100–103。

原代码：

<!-- source: src/platform/worker/Plugin/PluginService.cpp:55-65 -->
```cpp
bool PluginService::Start()
{
    PluginServiceState expected = PluginServiceState::kCreated;
    if (!m_state.compare_exchange_strong(expected, PluginServiceState::kRunning)) {
        return m_state.load() == PluginServiceState::kRunning;
    }
    if (bthread_start_background(&m_expiryThread, nullptr, ExpiryRoutine, this) != 0) {
        m_state.store(PluginServiceState::kCreated);
        return false;
    }
    return true;
```

<!-- source: src/platform/worker/Plugin/PluginService.cpp:68-80 -->
```cpp
void PluginService::Stop()
{
    PluginServiceState expected = PluginServiceState::kRunning;
    if (!m_state.compare_exchange_strong(expected, PluginServiceState::kStopping)) {
        return;
    }
    {
        std::lock_guard<bthread::Mutex> lock(m_waitMutex);
        m_waitCondition.notify_all();
    }
    if (m_expiryThread != 0) {
        bthread_join(m_expiryThread, nullptr);
        m_expiryThread = 0;
```

`kRunning` 先于线程创建及句柄写入对外可见；第二个 `Stop()` 遇到 `kStopping` 会直接返回。
因此“状态已运行”“停止已返回”不能直接说明资源已建好或已排空。线程句柄不是 atomic，也未处在与状态共同的
生命周期边界内，调用者必须额外知道谁负责串行化。

**性质：**与既有“Start/Stop 串行化”和“多字段不变量共用同步边界”的要求存在静态差异。
当前 WorkerApp 的生命周期状态机串行调用该服务，正式使用路径可能遮蔽风险；未复现并发故障。

**方案：**由 runtime 的同一个生命周期 mutex/condition 维护阶段、句柄及停止完成；需要时增加 `kStarting`，
成功建立资源后发布运行，同代第二个停止者等待排空。join/回调不能在导致自身等待或回调重入死锁的锁域内执行。
core 与路由规则不变。对应 CR03。

**验收：**保留顺序幂等测试，增加线程创建期间 Stop、两个 Stop 等待同代完成的受控交错测试；复用 WorkerApp
启动失败回滚、并发停止及启动中停止测试；保持 Master 重启后的重新登记行为。
当前 WorkerApp 不支持同一对象停止后重新 Start，不能把 Master 重启测试当作这种验收。
压力和 TSan 是补充，不能替代确定性交错测试。

### R02 · P2：完成权协议隐含在字段组合和方法顺序中

位置：[PluginRuntime.cpp](../../src/platform/plugin/Runtime/PluginRuntime.cpp#L84) 84–146、407–450。

<!-- source: src/platform/plugin/Runtime/PluginRuntime.cpp:107-119 -->
```cpp
        ExecutionDone TakeCompletion()
        {
            if (m_done) {
                m_callbackPending = true;
            }
            return std::exchange(m_done, {});
        }
        void ScheduleNotification(ExecutionOutcome result)
        {
            if (HasCompletion()) {
                m_notification = std::move(result);
                m_callbackPending = true;
            }
```

<!-- source: src/platform/plugin/Runtime/PluginRuntime.cpp:438-449 -->
```cpp
            auto completion = notification->TakeCompletion();
            auto result = notification->TakeNotification();
            lock.unlock();
            Deliver(std::move(completion), std::move(result));
            lock.lock();
            notification->MarkCompletionReturned();
            std::shared_ptr<Run> next;
            if (queued) {
                queuedBytes -= notification->Request().input.data.size();
                completingQueued.remove(notification);
            } else {
                next = ReleaseRun(notification);
```

`m_callbackPending` 同时表示已排队或正在交付；`HasCompletion()` 实际表示完成权尚可接管。
调用方必须按序领取回调、领取结果、锁外交付、记录尾部返回。单独读某个方法不足以得知合法状态。

**性质：**设计判断。实际算法与通知是两条独立生命周期，当前延迟释放槽位和两个通知线程都有真实目的。

**方案：**继续用私有 `Run` 和既有 Runtime 锁，明确完成权的可领取、已排队、交付中、已交付状态；通知的
回调与结果一次领取，减少调用者拼顺序。执行状态保持独立，不建一个把所有组合混在一起的大枚举或新 Manager。
在对象附近放简短状态表与释放条件。对应 CR02/CR03。

**验收：**调用超时后实际槽位保留、硬看门狗、通知阻塞不暂停其他期限、算法先返回而回调尾部未退出、排队
超时仍占字节和名额、立即完成、停止竞争。对应 `PluginRuntimeTest` 的现有针对性用例。

### R03 · P2：bool + optional 要求调用者猜准入结果

位置：[WorkerTypes.h](../../src/platform/master/Worker/WorkerTypes.h#L90) 90–95；
[JobService.cpp](../../src/platform/master/Job/JobService.cpp#L185) 185–196；
[WorkerDirectory.cpp](../../src/platform/master/Worker/WorkerDirectory.cpp#L189) 189–218。

<!-- source: src/platform/master/Worker/WorkerTypes.h:90-95 -->
```cpp
/** @brief 单个精确执行合同的容量准入结果。 */
struct WorkerAdmission
{
    bool knownRelease = false;
    std::optional<PayloadSchema> outputSchema;
};
```

真正业务结果是“无在线匹配合同”“有合同但单实例容量不支持”“允许提交并给出输出 schema”。
结构允许表达四种字段组合，其中 `knownRelease=false` 但 schema 存在没有业务意义。
`knownRelease` 还隐含 operation/input schema 匹配，不只是知道发布存在。

**方案草图（尚未实现/编译）：**

```cpp
enum class AdmissionFailure
{
    kNoMatchingContract,
    kCapacityUnsupported
};
using WorkerAdmission = std::variant<PayloadSchema, AdmissionFailure>;
```

成功直接给 schema，失败直接给原因，调用者不再解释字段组合。保留单个实际容量 profile 和当前 HTTP 404/400
映射，不把两个实例的输入/输出极值拼接。对应 CR01。

**验收：**目录独立容量配置、未扫描但已过期会话、明确错误映射，目录/Service/JobService 消费者编译。

### R04 · P2：关键执行事实藏在位置式参数中

位置：[PluginService.cpp](../../src/platform/worker/Plugin/PluginService.cpp#L180) 180–186；
同类调用在 WorkerClient、PluginClient、JobTable、PluginRuntime；定义见
[ExecutionContract.h](../../src/platform/common/Execution/ExecutionContract.h#L89) 89–96。

<!-- source: src/platform/worker/Plugin/PluginService.cpp:180-186 -->
```cpp
    } catch (const std::exception& error) {
        complete(ExecutionOutcome::Failed(
            ExecutionCode::kInternal, "调用插件异常：" + std::string(error.what()), {}, std::nullopt, true
        ));
    } catch (...) {
        complete(ExecutionOutcome::Failed(ExecutionCode::kInternal, "调用插件发生未知异常", {}, std::nullopt, true));
    }
```

`{}, std::nullopt, true` 需要反查声明才能得知诊断为空、无外部错误码、算法可能仍在运行。
最后一个事实决定资源生命周期，却在调用处最难辨认。当前调用没有被证明传错；这是表达成本。

**方案草图（尚未实现/编译）：**保留 `Failed(code, message)`；复杂调用接收相关详情值。

```cpp
struct ExecutionFailureDetails
{
    std::string diagnostics;
    std::optional<int> externalCode;
    bool executionMayContinue = false;
};

ExecutionFailureDetails details;
details.executionMayContinue = true;
return ExecutionOutcome::Failed(ExecutionCode::kInternal, "调用插件发生未知异常", std::move(details));
```

该值承载三个真实相关字段，不为每个参数创建包装，不要求 C++20，不引入 Factory 层级。对应 CR02。

**验收：**ExecutionContract、ExecutionV3Codec 与两跳 Client 超时消费者；wire 错误字段、默认值、诊断额度
和 `execution_may_continue` 原样保留。

### R05 · P2：终态接口把不变量暴露给 Registry 拼装

位置：[JobTable.cpp](../../src/platform/master/Job/JobTable.cpp#L110) 110–121；
[JobRegistry.cpp](../../src/platform/master/Job/JobRegistry.cpp#L154) 154–174。

<!-- source: src/platform/master/Job/JobTable.cpp:110-121 -->
```cpp
bool JobTable::CompleteJob(
    const std::string& jobId, const ExecutionOutcome& outcome, std::optional<JobResultMetadata> result,
    JobFailureStage stage, JobTimePoint now, JobWallTimePoint wallNow
)
{
    const auto found = m_jobs.find(jobId);
    if (found == m_jobs.end() || found->second.state != JobState::kPublishing ||
        outcome.IsSucceeded() != result.has_value() || (outcome.IsSucceeded() && now >= found->second.deadline)) {
        return false;
    }
    CommitTerminal(found->second, outcome, std::move(result), stage, now, wallNow);
    return true;
```

成功/失败由 outcome、metadata、stage 共同表达。超时转换又要同步改变 metadata 和清理标记。
返回 bool 混合记录缺失、已终态、组合无效和迟到成功，理解清理路径要反复核对多个变量。

**方案：**core 接收不带大载荷的明确终态值：成功包含 metadata，失败包含 code/stage/有限诊断；也可用
意图明确的成功/失败提交接口。只有调用者确实需要时，返回已提交、已有终态、期限已到等结果。
Registry 继续拥有时钟、锁、存储和文件释放，core 不做 I/O。对应 CR01/CR03。

**必须保留：**阻塞发布前后的期限复核和锁内终态竞争不是可删的重复校验。

**验收：**JobTable/JobRegistry 重复完成、发布阻塞期间超时、迟到成功不能覆盖终态、慢磁盘不阻塞查询、
最后下载者退出后释放物理额度。

### R06 · P2：两跳 Client 复制相同 RPC 失败分类

位置：[WorkerClient.cpp](../../src/platform/master/Worker/WorkerClient.cpp#L127) 127–156；
[PluginClient.cpp](../../src/platform/worker/Plugin/PluginClient.cpp#L165) 165–202。

<!-- source: src/platform/master/Worker/WorkerClient.cpp:129-141 -->
```cpp
            if (controller.Failed()) {
                if (controller.ErrorCode() == static_cast<int>(brpc::ERPCTIMEDOUT)) {
                    return ExecutionOutcome::Failed(
                        ExecutionCode::kTimeout, "Worker RPC 超时：" + controller.ErrorText(), {}, std::nullopt, true
                    );
                }
                if (controller.ErrorCode() == brpc::EINTERNAL) {
                    return ExecutionOutcome::Failed(
                        ExecutionCode::kInternal, "RPC 服务内部错误", {}, std::nullopt, true
                    );
                }
                if (controller.ErrorCode() == brpc::EREQUEST) {
                    return ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "RPC 服务拒绝请求");
```

PluginClient 有同形分支，只把目标文案换成插件；两者也分别维护容量拒绝、传输失败及通道保留/退休规则。
读者要逐项判断近似代码的差异是否有业务含义，修改分类需双份对照。

**方案：**只在公共 RPC 支持目标提取窄的失败分类，给出结果及明确通道动作；各 Client 继续管理自己的
缓存、实例身份复核、Stub 和请求状态。PluginClient 的实际插件回执/fencing 保留。
不能让 Master 链接 Worker 实现，不能把两者套入通用 Client 继承层级。对应 CR05。

**验收：**两跳真实 RPC 的超时保留通道、容量拒绝、不重试、Client 析构后请求保活、旧实例迟到完成不删除
新实例缓存；新增/复用窄分类表驱动测试，保持各 Client 集成验证。

### R07 · P2：`tlDb` 中途表示强度，名字与单位失配

位置：[SectionSolvePostprocess.cpp](../../src/modules/acoustic/Internal/SectionSolvePostprocess.cpp#L123)
24–58、123–145。

<!-- source: src/modules/acoustic/Internal/SectionSolvePostprocess.cpp:127-142 -->
```cpp
    RequirePeak(ArrayBytes(pressure.size(), sizeof(double)));
    result.tlDb.resize(pressure.size());
    for (std::size_t index = 0; index < pressure.size(); ++index) {
        const float intensity = std::abs(pressure[index]) * std::abs(pressure[index]);
        result.tlDb[index] = intensity;
    }
    SmoothIntensity();
    for (auto& value : result.tlDb) {
        float amplitude = static_cast<float>(std::sqrt(value));
        if (!std::isfinite(amplitude)) {
            throw std::runtime_error("声压或强度包含非有限值，无法形成有效 TL");
        } else if (amplitude < 1e-8f) {
            amplitude = 1e-8f;
        }
        const float tl = static_cast<float>(-20.0 * std::log10(amplitude));
        value = tl;
```

`result.tlDb` 先保存强度，`SmoothIntensity()` 也直接借用该字段，之后才变为 dB。
读者依据字段名建立的物理含义在这一阶段不成立，新增日志、统计或提前访问容易误读。

**方案：**使用名字明确的局部强度缓冲，平滑函数显式消费它，原地完成 dB 转换后移动到 `result.tlDb`。
不另复制整场，不创建新的状态类。若预算遍历原来统计 result 成员，移为局部必须显式计入峰值，
尤其与平滑临时数组同时存活的阶段。对应 CR04。

**验收：**冻结 18 组 TL 参考、薄轴平滑镜像边界、非有限数值、实测分配峰值。保留 float 强度/振幅转换、
循环与归约次序和显示阈值，不能借改名重排公式。

### R08 · P2：枚举数字与转换数组位置隐式绑定

位置：[SectionSolveInput.cpp](../../src/modules/acoustic/Internal/SectionSolveInput.cpp#L18) 18–22、127–145；
[InputContract.cpp](../../src/modules/acoustic/InputContract.cpp#L173) 173–177；公开 SolverParameters。

<!-- source: src/modules/acoustic/Internal/SectionSolveInput.cpp:18-23 -->
```cpp
template <class TEnum, class TValue, std::size_t Size>
TValue MapEnum(TEnum value, const std::array<TValue, Size>& choices)
{
    const auto index = static_cast<std::size_t>(value);
    return choices[index];
}
```

<!-- source: src/modules/acoustic/Internal/SectionSolveInput.cpp:135-141 -->
```cpp
        beam.beamType.SetBeamWidthType(MapEnum(
            input.solver.beamWidth,
            std::array{Width::kMinimum, Width::kSpaceFilling, Width::kWKB, Width::kCerveny, Width::kNone}
        ));
        beam.beamType.SetBeamCurvatureType(
            MapEnum(input.solver.beamCurvature, std::array{Curvature::kSingle, Curvature::kDouble, Curvature::kZero})
        );
```

理解映射要同时核对公开编号、区间校验和数组位置。当前映射正确、输入在先验证，不能因此报告当前越界。
问题是新增成员时编译器难以提醒遗漏/错位，数字关系承担了隐含业务职责。

**方案：**在现有转换文件用 `ToEngineBeamWidth` 等明确 switch；若保留表，显式列出源枚举→目标枚举。
InputContract 继续唯一维护合法值和支持组合，公开/协议编号不变。对应 CR05。

**验收：**每个公开枚举映射、未知值拒绝、Cerveny 不支持组合、冻结数值夹具和协议帧。

### R09 · P2：大块条件链输出笼统诊断，部分条件同路径重查

位置：[TaskPlanner.cpp](../../src/sdk/acoustic/TaskPlanner.cpp#L14) 14–23；
[InputContract.cpp](../../src/modules/acoustic/InputContract.cpp#L51) 51–62、173–189。

<!-- source: src/sdk/acoustic/TaskPlanner.cpp:14-23 -->
```cpp
    if (!std::isfinite(request.longitudeDeg) || request.longitudeDeg < -180.0 || request.longitudeDeg > 360.0 ||
        !std::isfinite(request.latitudeDeg) || std::abs(request.latitudeDeg) > 90.0 ||
        !std::isfinite(request.frequencyHz) || request.frequencyHz <= 0.0 || request.frequencyHz > 1000000.0 ||
        !std::isfinite(request.maxRangeM) || request.maxRangeM <= 0.0 || request.maxRangeM > 1000000.0 ||
        !std::isfinite(request.rangeStepM) || request.rangeStepM <= 0.0 || !std::isfinite(request.depthStepM) ||
        request.depthStepM <= 0.0 || request.bearingsDeg.empty() || request.bearingsDeg.size() > 64 ||
        !std::all_of(request.bearingsDeg.begin(), request.bearingsDeg.end(), [](double value) {
            return std::isfinite(value);
        })) {
        return invalid("坐标、频率、范围、网格或方位数量无效；首期最多 64 个方位");
```

经纬度、频率、距离、步长、方位数合并为一个失败说明，用户和审查者都要重新检查全部字段。
InputContract 在同一 `ValidateInput` 路径调用 CheckParameters 后，又重查相同射线/角度/步长条件，
与真正新增的箱体相对网格覆盖条件混在一起。

同一分支中的传播箱体上限（距离 10^7 m、深度 10^5 m）及相对网格的严格覆盖仍是新增约束，必须保留。
CheckParameters 对箱体只检查有限且非负；NormalizeParameters 在 ValidateInput 之后执行，
还需独立复核量化后的有效性，不能把该 Require 整块删除。

**方案：**在已有函数内按业务约束分组，给字段及限制的具体诊断；标量合法性与介质/网格覆盖分开。
只移除同一路径、同一值、同一约束的复查，保留量化后和 SDK/远端两个独立信任入口的验证。
不为每个 if 建一个 helper 或类。对应 CR06。

**验收：**边界/非法输入、支持组合、量化后角度/箱体失效；维持物理错误先于容量错误的既有顺序。
诊断文本调整如被外部消费者依赖，需同步记录与验证。

### R10 · P2：SDK 预算系数散落，规则要跨文件拼接

位置：[AcousticClient.cpp](../../src/sdk/acoustic/AcousticClient.cpp#L98) 98–103、221、266、449–454；
[TaskPlanner.cpp](../../src/sdk/acoustic/TaskPlanner.cpp#L67) 67–70。

<!-- source: src/sdk/acoustic/TaskPlanner.cpp:65-70 -->
```cpp
    const auto fieldBytes = InputContract::ResultBytes(grid);
    const auto taskCount = plan.TaskCount();
    // 保留全部角色结果；四份额外预留覆盖 HTTP 字节、protobuf 扩容和转换数组。
    // 来源、参数与告警另留 32 KiB/份；用除法比较避免总量乘法溢出。
    if (!fieldBytes || *fieldBytes + 32768 > maxResultBytes / (taskCount + 4)) {
        return CalculationError{CalculationErrorCode::kCapacity, "按所选声速覆盖深度预留的总结果或单断面网格超过预算"};
```

<!-- source: src/sdk/acoustic/AcousticClient.cpp:449-454 -->
```cpp
    explicit Impl(ClientOptions input)
        : options(std::move(input))
        , reader(environment::EnvironmentReaderOptions{
              8, 8 * 1024 * 1024, 65536,
              std::min<std::size_t>(2 * 1024 * 1024, options.maxBufferedInputBytes / sizeof(double) / 6)
          })
```

`32768` 在环境/结果预留中重复出现；输入复制预留的 `6` 分散在读取器上限与准备阶段；
额外结果预留份数 `4` 只在部分位置解释。读者难以确认同义系数是否同步，位置式选项还要查字段顺序。

**方案：**在 SDK 的实际预算职责处维护具名常量和少量有用途的预算函数；命名字段构造读取器选项。
说明每个系数覆盖的同时存活对象。输入暂存、结果、协议、求解工作预算继续独立，不能建立跨层通用预算框架。
相同数值只有实际职责相同才复用。对应 CR02/CR05。

**验收：**保留 `(taskCount + 4) × (fieldBytes + 32 KiB)`、六份输入预留和整数除法比较；SDK Core 已有
恰好足够/少 1 字节测试，补确认读取器与准备限制共用同义系数。

### R11 · P2：安装对象的有效状态依赖 `_validate()` 创建属性

位置：[component_manager.py](../../scripts/deploy/component_manager.py#L128) 128–211、222–273。

<!-- source: scripts/deploy/component_manager.py:141-154 -->
```python
    def run(self):
        self._validate()
        with tempfile.TemporaryDirectory(prefix="dcp-install-") as temporary:
            self._backup = Path(temporary)
            try:
                self._open_registry()
                self._apply()
                self._commit()
            except Exception:
                self._rollback()
                raise
            finally:
                if self._connection:
                    self._connection.close()
```

构造只建立 connection/touched/pending 等字段；`_packages/_old/_owners/_planned/_installed/_database`
在 `_validate()` 中出现，后续方法默认这些属性齐备。私有调用次序当前固定，未证明有执行错误；
理解对象完整状态却必须把四个阶段与所有属性写入点读一遍。

**方案：**校验与计划构造产生一个具名安装计划值，执行对象显式拥有它及回滚日志；同一类的私有方法继续
组织 apply/commit/rollback。计划含实际相关数据，不按阶段拆多个服务。保留随机暂存目录、共锁、共享资产、
数据库事务与回滚的完整责任。对应 CR07。

**验收：**单组件/批量事务、数据库提交失败、回滚部分失败、管理员配置与 `.pending` 保留、共享文件冲突；
现有 `test_package_install.py` 和组件安装系统测试按受影响范围执行。

### R12 · P2：旧注释和无消费者常量产生错误系统模型

位置：[WorkerRegistration.cpp](../../src/platform/master/Worker/WorkerRegistration.cpp#L86) 86；
[WorkerService.h](../../src/platform/master/Worker/WorkerService.h#L97) 97–101；
[PluginConstants.h](../../src/platform/plugin/PluginConstants.h#L18) 18–32。

<!-- source: src/platform/master/Worker/WorkerRegistration.cpp:86-90 -->
```cpp
    // 顺序投影与会话移除回调都在票号锁外；过时投影由单调 sequence 拒绝。
    m_workerService.PublishRegistration(change);
    result.accepted = change.result.accepted;
    result.message = change.result.accepted ? "Worker 登记成功" : "Worker 实例登记失败";
    return result;
```

<!-- source: src/platform/plugin/PluginConstants.h:18-25 -->
```cpp
constexpr std::uint32_t kPluginProtocolVersion = 3;

// ===== 插件边界共享结果码 =====
// 仅保留实际使用者；其余历史结果码随 v1 元数据链删除

constexpr int kPluginErrorOk = 0;
constexpr int kPluginErrorAlgorithmRuntime = 2003;
constexpr int kPluginErrorMissingParam = 4005;
```

当前注册发布只标记变化，后台取得最新完整目录快照对账，不靠这里所说的 sequence 拒绝旧投影。
`ExpireSessions` 注释说扫描并收敛 Job，实际只目录移除、变化标记与锁外通知。
上面协议/三个错误码和 `kPluginRegistrationRpcTimeoutMs` 在当前生产/测试/脚本中只有定义，无消费者，
但注释说“仅保留实际使用者”。实际 v3 使用 `protocol::kExecutionProtocolVersion` 和 ExecutionCode。

**性质：**代码/注释与符号搜索可确认的事实；如何清理和分组属于实现选择。

**方案：**更新接口说明到完整快照与实际移除责任，删除无消费者的内部历史常量，保留真实外部 ABI 值。
不恢复旧实现来迎合旧注释。职责/同步机制改动时同步查 README/Doxygen。对应 CR08。

**验收：**全跟踪符号搜索和安装边界复核；纯注释不造新测试，删除内部常量验证相关消费者编译。

### R13 · P2：有效 CLI 配置通过改写全局变量传给 loader

位置：[AcousticTlMain.cpp](../../src/plugins/Builtin/acoustic_tl/AcousticTlMain.cpp#L73) 73–82、90–104、178–180；
对照 Model 的 `LoadModel(modelDirectory, databasePath, error)`。

<!-- source: src/plugins/Builtin/acoustic_tl/AcousticTlMain.cpp:98-104 -->
```cpp
        const dcp::YamlReader reader(FLAGS_config);
        if (gflags::GetCommandLineFlagInfoOrDie("plugin_db").is_default) {
            reader.Fill("plugin_db", FLAGS_plugin_db);
        }
        if (gflags::GetCommandLineFlagInfoOrDie("log_file").is_default) {
            reader.Fill("log_file", FLAGS_log_file);
        }
```

<!-- source: src/plugins/Builtin/acoustic_tl/AcousticTlMain.cpp:73-79 -->
```cpp
std::optional<dcp::plugin::LoadedPlugin> Load(dcp::PluginDescriptor descriptor, std::string& error)
{
    const dcp::plugin::PluginIdentityResolver resolver(FLAGS_plugin_db);
    const auto identity = resolver.Resolve(descriptor.pluginId, descriptor.version, descriptor.packageDigest);
    if (identity.status != dcp::plugin::IdentityResolveStatus::kFound || !identity.release) {
        error = "内置 TL 发布身份校验失败：" + identity.message;
        return std::nullopt;
```

Load 看似只依赖 descriptor，实际读取先被 YAML 填充过的全局数据库路径。
读者必须跨过 flags、YAML 覆盖、inspect/verify/service 分支才能确认有效配置来源。
两个具体 Main 的公共 `describe_config` 字段和退出编排也有同形重复。

**方案：**CLI 全局止于边界，解析一次局部有效配置，显式捕获 databasePath 传入 Load。
公共值转换或编排只放现有 PluginProcessOptions/App 附近；具体摘要、身份和执行器继续分别装配。
不新建通用 Factory/Interface。对应 CR05/CR07。

**验收：**CLI/YAML 优先级、混用拒绝、inspect 无需身份库、verify 真正核验、describe_config、正式进程
启动/停止与退出码；不能为了抽公共代码改变插件特有配置。

### R14 · P2：Model 声明、接纳、输出各手写一份合同

位置：[ModelExecutor.cpp](../../src/plugins/External/Model/ModelExecutor.cpp#L46) 46–49、72–74；
[ModelMain.cpp](../../src/plugins/External/Model/ModelMain.cpp#L109) 109。

<!-- source: src/plugins/External/Model/ModelExecutor.cpp:46-49 -->
```cpp
    if (request.operation != "model.invoke" || request.input.schemaId != "model.json" ||
        request.input.schemaVersion != 1 || request.input.encoding != execution_contract::PayloadEncoding::kJson) {
        return ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "不支持的模型执行合同");
    }
```

<!-- source: src/plugins/External/Model/ModelExecutor.cpp:71-75 -->
```cpp
    const auto message = result.Message();
    execution_contract::ExecutionPayload output{
        "model.json", 1, execution_contract::PayloadEncoding::kJson, std::move(result).TakeResultData()
    };
    return ExecutionOutcome::Succeeded(std::move(output), message);
```

注册与执行分别维护 `model.invoke/model.json/1`；Main 的 encoding 依赖默认值，执行器显式要求 JSON。
目前没有失配，但理解和改协议要逐处比对。

**方案：**在具体 Model 模块维护少量真实 operation/schema/version 合同值，描述构造和执行器复用。
测试保留独立字面期望以检查冻结外部合同，不能生产/测试同步改错也通过。对应 CR05。

**验收：**不支持 operation/schema/encoding 拒绝、非法 JSON、成功输出、两种 Model ABI 与实际端到端链。

### R15 · P3：垂直阵公开配置没有讲清两种表示的优先级

位置：[SolverParameters.h](../../include/dcp/acoustic/SolverParameters.h#L66) 66–76；
[InputContract.cpp](../../src/modules/acoustic/InputContract.cpp#L223) 223–236；原核 VerticalArray。

<!-- source: include/dcp/acoustic/SolverParameters.h:66-76 -->
```cpp
/** @brief 垂直阵的显式配置；所有深度与阵元间距均为米。 */
struct VerticalArrayParameters
{
    bool enabled = false;
    std::size_t elementCount = 0;
    double elementSpacingM = 2.54;
    std::vector<double> elementDepthsM;
    double steeringAngleDeg = 0.0;
    bool normalizePower = true;
    int phaseSign = -1;
};
```

实际显式深度非空时优先使用其大小与数值，数量/间距不决定生成位置；关闭时一些不生效字段仍要满足合法性。
公开头没有说明这三类状态，“有效参数”仍保留这些输入字段，也没有解释参与计算的是哪一种表示。

**方案：**先补关闭、数量/间距生成、显式深度三种状态的 Doxygen 与 SDK 示例。保持历史优先级和公开 ABI，
内部必要时解析一次实际阵元数。不要直接把公开结构改为 variant 或把两种表示共存改成报错。
对应 CR04/CR08。

**验收：**关闭带数组、数量与显式数组不一致、仅数量、仅显式深度、阵元越界消费者；保持 Check/ApplyTo
成功路径无分配、显式深度优先及相干叠加。

### R16 · P3：数值公式缺少符号、单位与阶段说明

位置：[Step.cpp](../../src/modules/acoustic/Internal/Engine/Step.cpp#L20) 20–42；
EngineParameters 的 Ray2DPoint/SSPOutput 与 Step.h 的接口。

<!-- source: src/modules/acoustic/Internal/Engine/Step.cpp:22-32 -->
```cpp
    csq0 = sspOut0.c.real() * sspOut0.c.real();
    cnn0Csq0 = sspOut0.crr * std::pow(ray0.t(1), 2) - 2.0 * sspOut0.crz * ray0.t(0) * ray0.t(1) +
               sspOut0.czz * std::pow(ray0.t(0), 2);
    iSegz0 = iSegz;
    iSegr0 = iSegr;

    h = params.beam->deltas;
    urayt0(0) = sspOut0.c.real() * ray0.t(0);
    urayt0(1) = sspOut0.c.real() * ray0.t(1);

    ReduceStep2D(ray0.x, urayt0, iSegz0, iSegr0, topx, topn, botx, botn, h, params, rTopSeg, rBotSeg, iSmallStepCtr);
```

`t/p/q/tau`、`crr/crz/czz`、中点预测与边界缩步的关系要从公式反推。数学符号本身不是命名问题；
缺少局部物理含义/接口约束才是既有“物理公式注明含义”的文档缺口。

来源见 [Engine README](../../src/modules/acoustic/Internal/Engine/README.md) 和 SourceManifest：
Global fastAfModel 原实现快照 `e95e954bd95e38f0f3cb14e6c3ee9f23ce03ab3a`。不能归因为 AI。

**方案：**在类型附近给符号、坐标顺序、单位；在 Step2D 说明预测中点、边界缩步、组合推进与梯度跳变修正的
用途和来源。保留有意义的物理符号，不为长函数重排公式。对应 CR08。

**验收：**纯注释查格式；改标识符/公式表达则跑原核对照、常介质性质与相关插值性质。修复后的 PCHIP
不与原越界/未定义行为宣称等价。

### R17 · P2：通用验证入口承担专用诊断证据协议

位置：[verify.py](../../scripts/verify.py#L116) 116–208、232–243；
测试证据生产者 `test/acoustic/diagnostics/RunPchipDiagnostics.py`。

<!-- source: scripts/verify.py:152-160 -->
```python
    if (report["status"] != "passed" or not isinstance(available, list) or not available or
            not all(isinstance(name, str) and re.fullmatch(r"[a-z][a-z0-9_]*", name) for name in available) or
            len(set(available)) != len(available) or selected != available or
            report["passed"] != len(available) or report["failed"] != 0 or
            len(report["runs"]) != len(selected) or
            any(record["case"] != name or record["exitCode"] != 0 for name, record in zip(selected, report["runs"])) or
            report["listing"]["exitCode"] != 0 or report["build"]["exitCode"] != 0 or
            not (directory / "pchip_diagnostics").is_file()):
        raise ValueError("诊断没有完整成功及链接产物")
```

通用 format/tidy 入口硬编码 PCHIP 的测试名、源码集合、report 字段和编译/链接证据；一条长 OR 同时
判断选择完整性、退出码和产物，只报“没有完整成功及链接产物”。理解普通 tidy 的特殊路径需要掌握专用报告协议。

**性质：**必要证据核验的职责组织与诊断问题，不是建议降低核验。拒绝过期、缺失或补造数据库是正确行为。

**方案：**将专用证据验证集中在其实际诊断支持位置，通用入口只取得已核验的真实数据库。
若专用依赖仍小且只有一处，先保留同文件并按测试完整性、输入摘要、编译记录、链接记录给具体错误。
不为了两类数据库造通用插件系统，不删除任何当前保护。对应 CR05/CR06/CR09。

**验收：**test_verify 的当前摘要、全用例成功、编译/链接记录不一致、缺产物、旧证据拒绝等失败路径；
实际 PCHIP 诊断仍产生并消费真实数据库。

### R18 · P3：业务 Options 混入任意测试回调

位置：[StandaloneApp.h](../../src/platform/standalone/App/StandaloneApp.h#L44) 44–51；调用点 App.cpp 81、154。

<!-- source: src/platform/standalone/App/StandaloneApp.h:44-51 -->
```cpp
        std::string workerEndpoint = kDefaultStandaloneWorkerEndpoint;  ///< localhost 固定 Worker endpoint
        std::string pluginRuntimeDatabasePath = kDefaultStandalonePluginRuntimeDatabasePath;
        std::size_t workerMaxInputBytes = 16 * 1024 * 1024;
        int workerMaxConcurrency = kDefaultStandaloneWorkerMaxConcurrency;
        std::vector<std::string> allowedPluginEndpointHosts;
        std::int64_t pluginHeartbeatTimeoutMs = kDefaultPluginHeartbeatTimeoutMs;
        std::function<void()> beforeStopDrain;       ///< 测试停止屏障；不得重入生命周期操作
        std::function<bool()> failAfterMasterStart;  ///< 测试启动回滚注入
```

回调有中文约束且为确定性并发/回滚测试提供了真实价值；但业务配置读者也得学习故障注入和任意代码执行。

**方案：**在下一次相关修改时把测试控制与业务 Options 分开，或采用范围明确的内部接缝。
保留确定性屏障、异常隔离和现有回归，不用随机 sleep 替代，不建没有生产用途的接口。对应 CR07。

**验收：**启动回滚后重试、并发同代 Stop、Start 等待旧代排空；YAML/CLI 不受影响。

### R19 · P3：Standalone 的停止依赖顺序维护两份

位置：[StandaloneApp.cpp](../../src/platform/standalone/App/StandaloneApp.cpp#L44) 44–59、162–173。

<!-- source: src/platform/standalone/App/StandaloneApp.cpp:44-55 -->
```cpp
    const auto rollback = [this]() {
        if (m_master) {
            m_master->Close();
        }
        if (m_worker) {
            m_worker->Stop();
            m_worker.reset();
        }
        if (m_master) {
            m_master->Stop();
            m_master.reset();
        }
```

两条路径都遵循 Master Close→Worker Stop→Master Stop，但回滚在 Worker Stop 后立即 reset，
正常停止在两个 Stop 后统一释放。前者用成员，后者用移出的局部资源；
读者要比较停止顺序和释放时点，改变合同容易漏一处。

**方案：**只在 Standalone 内收拢资源清理顺序；收拢前确认释放时点差异是否有意，保持既有资源保活、
各路径的生命周期锁、代际记录和 ready 发布责任。
不要把 Master、Worker、Plugin 生命周期抽成一套通用状态机。对应 CR03/CR05。

**验收：**现有 Standalone 生命周期与配置消费者，核对 Stop 与析构的实际顺序；旧代实际排空后才允许新代启动。

### R20 · P2：机械门禁与 CLI 合同冲突，规则难以执行

位置：[ci.yml](../../.github/workflows/ci.yml#L17) 输出流检查；
[AcousticTlMain.cpp](../../src/plugins/Builtin/acoustic_tl/AcousticTlMain.cpp#L111) 111–117；
ModelMain 和 PluginProbeMain 的对应输出。

<!-- source: .github/workflows/ci.yml:17-20 -->
```yaml
      - name: Check for banned patterns (std::cerr / std::cout)
        run: |
          ! grep -rn "std::cerr\|std::cout" src/ --include="*.cpp" --include="*.h" \
            | grep -v "// .*std::cerr\|// .*std::cout\|^src/master/MasterApp.h"
```

<!-- source: src/plugins/Builtin/acoustic_tl/AcousticTlMain.cpp:111-117 -->
```cpp
        std::cout << nlohmann::json{{"instance_name", options.instanceName},
                                    {"endpoint", options.advertiseEndpoint},
                                    {"worker_endpoint", options.workerEndpoint},
                                    {"shutdown_timeout_ms", options.shutdownTimeout.count()},
                                    {"log_file", FLAGS_log_file}}
                         .dump()
                  << '\n';
```

当前 CI blanket 搜索输出流，例外仍指向旧 `src/master/MasterApp.h`；而正式 inspect/describe_config/Probe
需要 stdout JSON，早期错误也使用 stderr。照规则删输出会破坏消费者，改成别的输出函数只是在绕过字面检查。

**实际复验：**在当前源码执行该 CI 原命令，退出 1，命中 16 行。这里证明该检查失败，没有证明整个 CI
其余步骤的当前结果，也不代表业务代码违反 AGENTS 的日志要求。

**方案：**明确协议 stdout、日志初始化前 stderr 与运行时日志的用途及范围，针对实际边界检查。
保留 JSON stdout 的纯净和正式运行日志要求；必要例外收在明确文件/入口，不能全目录关闭日志规则。
不通过替换输出函数来伪装通过。对应 CR09。

**验收：**检查器范围/失败路径测试，加实际三个 CLI 的 stdout JSON 消费；现有 model CLI、dcpctl 状态
和插件配置合同继续通过。本轮只报告，没有修改 CI 或生产代码。

### R21 · P1：完成权状态掩盖了“算法仍可能执行”的独立事实

位置：[JobRegistry.cpp](../../src/platform/master/Job/JobRegistry.cpp#L92) 92–175；
[JobTable.cpp](../../src/platform/master/Job/JobTable.cpp#L69) 69–79、151–167。

Registry 对成功和失败回执都先调用 BeginCompletion，之后在锁外处理，最后重新取得锁提交终态。
BeginCompletion 不接收执行事实，统一改变阶段：

<!-- source: src/platform/master/Job/JobTable.cpp:76-79 -->
```cpp
    auto record = found->second;
    found->second.state = JobState::kPublishing;
    found->second.updatedAt = wallNow;
    return record;
```

期限扫描则根据阶段推断执行事实：

<!-- source: src/platform/master/Job/JobTable.cpp:160-167 -->
```cpp
        CommitTerminal(
            record,
            ExecutionOutcome::Failed(
                ExecutionCode::kTimeout, "Job 已超过接纳时的执行期限", {}, std::nullopt,
                record.state == JobState::kRunning
            ),
            std::nullopt, JobFailureStage::kDeadline, now, wallNow
        );
```

**可发生的交错：**RPC 返回 Timeout/TransportFailure，并带有 `ExecutionMayContinue()==true` →
Registry 领取完成权、进入 Publishing → 总期限到达、Sweep 先提交终态 → 因不再 Running，写入 false →
Registry 的后续失败提交被拒绝。Publishing 包含失败完成，并不能证明算法真实退出。
因此单纯给阶段改名或合并更多状态都不够，缺的是事实在同步交接时的保存。

**本次证据：**已用当前 JobTable.cpp/ExecutionContract.cpp 编译独立诊断，依次执行
CreatePendingJob → MarkRunning → BeginCompletion → Sweep → CompleteJob。输出为：

```text
输入失败仍可能执行=true, 期限扫描提交数=1, 迟到失败提交=false, 终态仍可能执行=false
```

诊断代码和产物位于本地忽略目录 `build/verification/readability-20261005/CompletionFactProbe*`。
这确定了状态层的事实丢失；没有运行 Registry 的线程交错、真实 RPC 或完整进程链，不能写成生产事故已复现。
诊断退出 0 仅表示观察到上述模式，不表示缺陷已修复。

**方案：**在同一同步边界领取完成权时保存结果所携带的“仍可能执行”事实，期限扫描消费这一明确事实。
区分尚未派发、运行中不确定、成功算法已返回而文件仍在发布、失败回执仍可能执行。完成权、Job 终态、
实际算法生命周期继续分别表达；锁/时钟留在 Registry，core 接收显式时间点。
不要删除文件发布前后和提交前的期限复核。对应 CR03/CR10。

**验收：**在 Registry 受控交错中让携带 true 的失败回执暂停于领取完成权之后，推进期限并扫描，再恢复提交；
终态必须保留 true，重复/迟到完成不能改写。成功 fsync 阻塞期间的期限失败仍保留 false。
复用现有 [JobRegistryTest.cpp](../../test/master/unit/JobRegistryTest.cpp#L317) 的确定性测试设施，
同时保留 Running 超时、Pending 未派发、错误查询与 wire/HTTP 消费者。当前成功发布测试不覆盖这条失败路径。

### R22 · P2：环境错误分类随阶段变化，容量事实在初始化被丢失

位置：[AcousticClient.cpp](../../src/sdk/acoustic/AcousticClient.cpp#L188) 188–191、87–95；
[AcousticEnvironmentPreparer.cpp](../../src/sdk/acoustic/Preparation/AcousticEnvironmentPreparer.cpp#L17) 17–26。

初始化处理 Inspect：

<!-- source: src/sdk/acoustic/AcousticClient.cpp:188-191 -->
```cpp
        auto inspected = m_reader.Inspect(std::get<environment::DatasetSpec>(spec));
        if (const auto* error = std::get_if<environment::EnvironmentReadFailure>(&inspected)) {
            return CalculationError{CalculationErrorCode::kDataError, error->message};
        }
```

计算准备处理环境读取：

<!-- source: src/sdk/acoustic/Preparation/AcousticEnvironmentPreparer.cpp:17-26 -->
```cpp
PreparationFailure ReadFailure(const environment::EnvironmentReadFailure& failure)
{
    if (failure.code == environment::EnvironmentReadCode::kCapacity) {
        return {PreparationCode::kCapacity, failure.message};
    }
    if (failure.code == environment::EnvironmentReadCode::kInvalidInput) {
        return {PreparationCode::kInvalidInput, failure.message};
    }
    return {PreparationCode::kDataError, failure.message};
}
```

后者的 Capacity 再由 Client 映射为公开 Capacity；初始化把 Inspect 的所有错误映射为 DataError。
这是确定的分类差异/信息损失。现行 SDK 文档列出 Capacity/DataError，但未规定逐项环境映射矩阵，
因此不能直接宣称违反一个已经明确的公开分类合同。

**静态可达例：**合法选择的直接声速 NetCDF 一维坐标长度 131073。
[EnvironmentReader.cpp](../../src/modules/environment/EnvironmentReader.cpp#L137) 137–138 在读取坐标值前
报告 Capacity（上限 131072），Inspect 530–535 保留原码，Client 在网络发现前转成 DataError。
本次没有生成该文件或执行 SDK 复现。

**方案：**先明确 Environment → Preparation → SDK 的短分类表，再在 SDK 准备边界维护同义转换；
环境模块不依赖 SDK 错误。保留真正不同的域政策，例如求解输入容量错误与实际工作容量错误的插件映射
已有独立约定，不能为了统一而改掉。对应 CR05/CR06/CR10。

**验收：**消费者验证 Inspect 轴超限、局部读取数量超限、非法选择和文件错误的外部分类；
首错、停止新增派发与在途不确定性保持。测试真实边界输入，不只断言转换函数的枚举值。

### R23 · P2：SDK 回执校验额外维护完整求解参数结构知识

位置：[ResultAssembler.cpp](../../src/sdk/acoustic/ResultAssembler.cpp#L19) 19–25、65–76；
[SolverParameters.h](../../include/dcp/acoustic/SolverParameters.h#L67) 67–100。

<!-- source: src/sdk/acoustic/ResultAssembler.cpp:19-25 -->
```cpp
bool SameArray(const VerticalArrayParameters& first, const VerticalArrayParameters& second)
{
    return first.enabled == second.enabled && first.elementCount == second.elementCount &&
           first.elementSpacingM == second.elementSpacingM && first.elementDepthsM == second.elementDepthsM &&
           first.steeringAngleDeg == second.steeringAngleDeg && first.normalizePower == second.normalizePower &&
           first.phaseSign == second.phaseSign;
}
```

<!-- source: src/sdk/acoustic/ResultAssembler.cpp:67-75 -->
```cpp
    if (actual.fieldMode != requested.fieldMode || actual.beamType != requested.beamType ||
        actual.beamWidth != requested.beamWidth || actual.beamCurvature != requested.beamCurvature ||
        actual.beamShift != requested.beamShift || actual.absorptionModel != requested.absorptionModel ||
        actual.bottomBoundary != requested.bottomBoundary || actual.surfaceBoundary != requested.surfaceBoundary ||
        actual.soundSpeedInterpolation != requested.soundSpeedInterpolation || actual.rayCount != requested.rayCount ||
        actual.stepM != requested.stepM || actual.minLaunchAngleDeg != requested.minLaunchAngleDeg ||
        actual.maxLaunchAngleDeg != requested.maxLaunchAngleDeg || actual.boxRangeM != requested.boxRangeM ||
        actual.boxDepthM != requested.boxDepthM || !SameArray(actual.verticalArray, requested.verticalArray)) {
        return fail("声场结果有效参数与固定求解合同不一致");
```

当前字段比较完整，没有确认漏验。维护成本是新增参数除了数值合同和协议，还必须记得在 SDK 逐字段比较中
补一项；遗漏可以编译通过。[AcousticSdkCoreTest.cpp](../../test/acoustic/unit/AcousticSdkCoreTest.cpp#L271)
271–285 的篡改集合只改变有效参数中的 stepM、phaseSign，不证明所有成员的回执约束。

**方案：**在纯数值合同的所属位置维护精确有效参数匹配，SDK 调用它，并继续负责任务/角色/来源/实际轴关联。
不要改为“物理等价”、浮点容差或忽略不生效字段；当前合同是固定有效参数的精确匹配。
不引入参数 Manager、不增加复制或保留大场数组。对应 CR05/CR10。

**验收：**作为消费者篡改收到结果的各个有效参数成员，均拒绝且不覆盖已接收槽位；
新增成员同步补对应合同验证，保留精确匹配和移动接管。字段全集及匹配语义应在规则拥有处可核对。

### R24 · P2：接收网格公式重复，预算深度和实际深度却不能混同

位置：[TaskPlanner.cpp](../../src/sdk/acoustic/TaskPlanner.cpp#L57) 57–64；
[AcousticEnvironmentPreparer.cpp](../../src/sdk/acoustic/Preparation/AcousticEnvironmentPreparer.cpp#L206) 206–225。

<!-- source: src/sdk/acoustic/TaskPlanner.cpp:57-64 -->
```cpp
    const double ranges = std::floor(request.maxRangeM / request.rangeStepM) + 1.0;
    const double depths = std::floor(maximumDepthM / request.depthStepM) + 1.0;
    if (!std::isfinite(maximumDepthM) || maximumDepthM <= 0.0 || maximumDepthM > 100000.0 || !std::isfinite(ranges) ||
        !std::isfinite(depths) || ranges > 65536.0 || depths > 65536.0) {
        return CalculationError{CalculationErrorCode::kCapacity, "按所选声速覆盖深度预留的总结果或单断面网格超过预算"};
    }
    const ReceiverGrid grid{0.0, request.maxRangeM, static_cast<std::size_t>(ranges),
                            0.0, maximumDepthM,     static_cast<std::size_t>(depths)};
```

<!-- source: src/sdk/acoustic/Preparation/AcousticEnvironmentPreparer.cpp:206-212 -->
```cpp
    const double ranges = std::floor(section.maxRangeM / rangeStepM) + 1.0;
    const double depths = std::floor(sources.maximumDepth / depthStepM) + 1.0;
    if (!std::isfinite(ranges) || !std::isfinite(depths) || ranges > 65536.0 || depths > 65536.0 ||
        ranges * depths > static_cast<double>(kMaxCells) ||
        sources.sound.depthM.size() > kMaxCells / (sources.sound.rangeM.size() + 1)) {
        return PreparationFailure{PreparationCode::kCapacity, "接收或声速网格超出 2097152 点预算"};
    }
```

相同的 `floor(extent / step) + 1` 公式与每轴上限分别维护。前者用所选声速覆盖最大深度做保守预算，
后者用当前地形断面最大水深生成实际结果；不能合并深度来源，也不能改为提前读取全部方位。
由此生成的点数还要与 InputContract 按端点/点数产生的实际轴及回执 MatchesAxis 一致，
不能简单把请求步长解释为实际每段轴间距。

**方案：**在现有声学合同/准备职责维护一个具体纯网格推导规则，预算与实际准备分别传入自己的正确深度；
InputContract::Axis/MatchesAxis 继续维护坐标生成运算次序。单轴、总点数、编码和同时存活预算的职责仍分开。
对应 CR04/CR05/CR10。

**验收：**非整除步长、单点、恰好/超过上限、不同方位水深不同；保守预算不小于实际结果；
冻结坐标及数值不变，准备仍按方位惰性读取。不因为公式收拢而减少独立信任入口的校验。

### R25 · P2：协议预检的维护合同隐含在字段位置、名字和固定表大小中

位置：[SectionCodec.cpp](../../src/platform/common/Protocol/Acoustic/SectionCodec.cpp#L273) 273–314；
[acoustic_section_v1.proto](../../src/platform/common/Protocol/Acoustic/acoustic_section_v1.proto)。

<!-- source: src/platform/common/Protocol/Acoustic/SectionCodec.cpp:275-275 -->
```cpp
    std::array<std::array<std::size_t, 17>, 12> counts{};
```

<!-- source: src/platform/common/Protocol/Acoustic/SectionCodec.cpp:288-314 -->
```cpp
    void Count(const google::protobuf::FieldDescriptor& field, std::size_t amount, std::size_t maximum)
    {
        const auto message = static_cast<std::size_t>(field.containing_type()->index());
        const auto index = static_cast<std::size_t>(field.index());
        if (message >= counts.size() || index >= counts.front().size()) {
            throw std::invalid_argument("声场 v1 字段不在预检合同中");
        }
        auto& count = counts[message][index];
        if (amount > maximum - count) {
            throw std::invalid_argument("声场线格式重复字段超限");
        }
        count += amount;
    }
};
std::size_t RepeatedLimit(const google::protobuf::FieldDescriptor& field)
{
    if (field.name() == "speed_mps" || field.name() == "tl_db") {
        return kMaxSectionGridCells;
    }
    if (field.name() == "element_depths_m" || field.name() == "provenance") {
        return kMaxProvenanceRecords;
    }
    if (field.name() == "warnings") {
        return kMaxWarnings;
    }
    return kMaxAxisPoints;
}
```

**性质：**存在下标上限检查，不能报告为数组越界。当前 schema 正确，问题是演进时必须额外知道
descriptor 位置、固定计数维度和字段名对应的额度。element_depths_m 使用名为来源记录额度的常量；
两者当前恰好都是 64，但阵元数和来源记录并非同一业务规则。

**方案：**在 Codec 私有预检位置显式维护本版字段的配额策略与支持范围，阵元/来源额度分别按职责命名；
列明变更 proto 时必须核对的预检、读写转换、数值合同及回执消费者。不必立即建立通用协议框架，
也不能把预分配安全扫描与 Solve 的完整物理校验合并。对应 CR05/CR06/CR10。

**验收：**当前版本的所有重复字段策略明确覆盖；packed/非 packed、singular 分片重复、未知字段及解码工作额度
仍在 protobuf 分配前约束；演进字段需要明确接受/拒绝及版本兼容行为，测试保留独立的线上帧。
使用真实 schema 变更验证时才增加对应回归，不为本次文档表格造测试。


## 应保留并推广的正例

### Pending 接纳用作用域表达回滚责任

位置：[JobService.cpp](../../src/platform/master/Job/JobService.cpp#L128)。

<!-- source: src/platform/master/Job/JobService.cpp:128-136 -->
```cpp
    ~AdmissionGuard()
    {
        if (!m_committed) {
            m_registry.RemovePendingJob(m_jobId);
        }
    }
    AdmissionGuard(const AdmissionGuard&) = delete;
    AdmissionGuard& operator=(const AdmissionGuard&) = delete;
    void Commit() noexcept { m_committed = true; }
```

失败路径不用各自记忆 RemovePending；队列接纳后 Commit。责任集中，既减少遗漏，也减少读者要追踪的步骤。
无需推广为通用事务框架。

### 一次环境读取拥有完整资源会话

位置：[EnvironmentReader.cpp](../../src/modules/environment/EnvironmentReader.cpp#L463)。

<!-- source: src/modules/environment/EnvironmentReader.cpp:463-475 -->
```cpp
    ReadSession(Impl& owner, const DatasetSpec& spec)
        : m_owner(owner)
        , m_spec(spec)
        , m_fingerprint(Fingerprint(spec.selection.path))
        , m_file(spec.selection.path)
        , m_metadata(owner.GetMetadata(m_file.Id(), spec, m_fingerprint))
    {
    }
    DatasetInfo Inspect() const
    {
        VerifyIdentity();
        return m_metadata->info;
    }
```

ReadSession 持有 NcFile、元数据和文件身份，统一复核；C API/缓存同步与锁外地理采样分开。
这种抽象收拢真实责任，不能因为出现私有类就判断为过度设计。

### 接收结果先建立不变量，再移动交付

位置：[ResultAssembler.cpp](../../src/sdk/acoustic/ResultAssembler.cpp#L81)。

<!-- source: src/sdk/acoustic/ResultAssembler.cpp:81-92 -->
```cpp
std::optional<CalculationError> AcceptSectionResult(
    SectionResultMessage result, const ExpectedSection& expected, std::optional<SectionResultMessage>& accepted
)
{
    if (accepted) {
        return CalculationError{CalculationErrorCode::kProtocol, "声场结果重复到达已接收角色"};
    }
    if (const auto error = ValidateSectionResult(result, expected)) {
        return error;
    }
    accepted = std::move(result);
    return std::nullopt;
```

重复或关联校验失败不破坏已接受值，成功后移动接管；消费者无需恢复内部写入顺序。

### C ABI 内存接管覆盖异常路径

位置：[ModelLibrary.cpp](../../src/plugins/External/Model/ModelLibrary.cpp#L111)。

<!-- source: src/plugins/External/Model/ModelLibrary.cpp:111-121 -->
```cpp
            std::unique_ptr<char, decltype(&std::free)> outputOwner(nullptr, &std::free);
            char* deliveredOutput = nullptr;
            try {
                returnCode =
                    reinterpret_cast<int (*)(const char*, char**)>(m_impl->function)(input.c_str(), &deliveredOutput);
            } catch (...) {
                // 外部函数可能先写出 malloc 缓冲，再抛出异常；接管后再交给外层隔离。
                outputOwner.reset(deliveredOutput);
                throw;
            }
            outputOwner.reset(deliveredOutput);
```

外部函数可能先分配再抛异常，先接管才能隔离。这里的内层 try/catch 是真实所有权合同，不能为了减少嵌套删除。
ModelPackage、ModelLibrary、ModelExecutor 分别负责包、库/ABI、业务接纳，有独立变化原因。

其他正例：TaskService::Call 明确逆序释放上游捕获、PluginReservation、Permit；CalculationSession 唯一持有
TaskPlan；SectionSolve 不可移动并保有原核借用地址；ExecutionOutcome 封装成功/失败载荷不变量。

## B 轴：当前架构合同审查

本轴单独评估功能合同，不把 A 轴的设计建议直接等同于错误。

- **需要验证的静态差异 1 项：R01。**PluginService 公开 Start/Stop 的资源同步与既有串行化要求不一致。
  当前 App 调用已串行，未证明正式执行链存在并发故障；需要受控交错回归确认并修复内部接口语义。
- **状态层已复现的事实丢失 1 项：R21。**完成权阶段不能证明算法退出，JobTable 期限扫描却据此产生 false；
  Registry 完整受控交错和真实 RPC 消费者仍须验证。不能把状态层诊断扩大成整链生产复现。
- **确定的分类差异：R22。**环境 Capacity 在 SDK 初始化被转换为 DataError；完整公开映射政策未规定，
  因此先补政策与消费者证据，不把它当作已违反明确规范的结果。
- 已细读路径未发现足以确证的 SDK 本地求解、环境依赖声学、core 引入传输同步、Standalone 旁路执行、
 运维投影参与调度、超时直接释放算法资源等合同违规。该结论只适用于实际覆盖，不能推成全项目无缺陷证明。
- R02/R05 的复杂度有真实来源：完成通知不等于算法退出，结果发布前后必须重新判断期限。
  R06 必须保留实例身份与缓存复核；R07/R10 的表达重构必须保留同时存活预算。
- 科学内核必须保持精度、累计顺序、布局与冻结行为；PCHIP 的缺陷修正边界不能与旧未定义行为宣称一致。

## 优化按完整行为组织，问题清单用于定位

目标是让接口和局部实现承担应有解释责任，减少一次维护需要补全的隐藏知识。非目标是全仓换名、
追求零复杂度提示、更换算法、修改公网协议、SDK ABI、Model ABI 或部署政策。
本轮只落实审查与文档标准，附带独立状态诊断；以下生产重构均尚未实施。

| 阶段/完整行为 | 涉及位置与候选 | 依赖与风险 | 行为验收 |
|---|---|---|---|
| 0：补齐审查范围与责任 | S01–S04、下方未覆盖表；沿用现行架构/README | 不能把库存枚举当语义审查；发现可能推翻优先级 | 每条重点行为有事实/资源/规则拥有者，未覆盖部分单列 |
| 1：超时但实际执行未退出 | R01/R02/R04/R06/R21；Job、两跳 Client、Task、Runtime | 完成权与执行生命周期独立；不误驱逐健康宿主；并发风险最高 | Pending/Running/失败完成/成功发布的期限竞争；一次通知、不重放、真实尾部保活、实例隔离 |
| 2：成功发布、下载、过期 | R03/R05；Registry/Store/Http 下载获取候选 | 磁盘操作保持锁外；冻结元数据与租约；保留 409/410/404 | 慢写入/迟到成功不覆盖终态；已有下载读完整；最后使用者退出才归还额度 |
| 3：一次 Calculate 的输入、有效参数与回执 | R07–R10/R15/R16/R22–R25；SDK、Environment、Contract、Codec、Solver | 单轴/总量/同时存活预算不同；物理与线格式校验分工；数值和兼容敏感 | 非整除轴、保守/实际深度、阶段错误、篡改回执、恶意线格式；冻结 TL/坐标及实测峰值 |
| 4：插件启动、重登记与停止 | R12–R14/R18/R19；两个 Main、Host、Registration、Standalone | 初次登记失败可恢复；组件未排空保活与进程失败退出不同 | 初次失败/失租恢复不重放；在途超时；停止/重启换代；正式退出保障 |
| 5：包安装和可信验证入口 | R11/R17/R20；安装、verify、CI/CLI | 批量共享资产/事务回滚；预检证据不能造假；机械规则须符合产品合同 | 文件/数据库故障回滚、用户配置保留；旧证据拒绝；CLI JSON 与门禁一致 |

每阶段完成一个可验证行为，同时更新消费者、必要测试及当前文档。接口/协议/生命周期/CMake 变更按
verification.md 扩大验证；不把整张表自动当作全仓重构授权。

## 什么才算这一轮整改有效

不能承诺“修完 25 项就没有其他问题”。可以对明确范围形成可复查的完成证据：

1. **完整解释一条行为。**审查者从所属接口与主调用路径说明输入/结果、合法状态、错误、资源所有者及释放
   事件；成功、失败、超时、停止、迟到事件中与该行为相关的分支都有解释。若仍靠猜测补齐内部操作顺序，
   指出未闭合的具体合同。跨模块调用可以必要，不设跳转次数或函数行数硬门槛。
2. **演练一次规则变化。**例如新增求解参数、调整网格公式或改变一种超时政策。修改前能指出语义维护入口、
   必须变化的边界与需要验证的消费者；只有边界适配重复，业务决定不靠多处独立实现同步。演练是设计审查，
   不要求真的新增功能。这里记录的变化地图可作为起点，不能替代每次影响分析。
3. **行为证据与解释一致。**外部结果、目录影响、执行次数和资源释放一起验证。局部单元测试、集成测试、
   独立参考与容量实测各证明自己的范围；测试存在与历史通过不等于本次已通过。
4. **记录剩余范围。**已确认缺陷、静态候选、设计改善和未覆盖区分开；问题关闭说明做了什么和实际验证。
   没有发现问题与尚未审查是两种结论。
5. **标准在真实开发中执行。**后续相关修改按 CR10 留下简短行为/变化说明并接受审查，检查是否出现新的
   同义规则副本、旗标组合和隐藏顺序。标准文件写入只证明接入；本次没有这种后续实施效果证据。

因此局部整改、行为闭合与长期标准执行是三种不同交付。本报告完成问题分析与标准接入，没有宣称生产整改
完成，也没有宣称全仓语义审计完成。

## 已落实的日常标准

本轮已新增 [代码可理解性标准](../readability.md)，并在根 AGENTS 的“可理解性审查”中接入。
CR01–CR10 分别覆盖结果类型、调用语义、状态与完成权、单位/布局、规则维护、校验诊断、初始化、注释、
审查，以及完整行为/规则变化/验收证据。
docs README 已添加入口。沿用现有工具与 C++17，没有提高阈值或引入新依赖。

执行方式是相关修改时检查对应规则，审查意见给具体证据，复杂度提示用于定位，行为测试验证真实合同。
不新增“AI 风格检测器”，不按短函数或类数量评分，不要求为可读性意见编写复述实现的测试。

## 本次验证与未覆盖范围

实际完成：

1. `wsl -d Ubuntu-26.04 --cd /home/ss/workspace/dcp -- git status --short --branch`：源码快照与已有资源确认。
2. `git ls-files -z` 的上述选择、逐文件物理行数及 SHA-256：371 / 53,154，保存 inventory.json。
3. `rg` 全仓当前消费者与调用点搜索，以及报告样例、状态/资源责任和相关测试读取。
4. 在 WSL 复验 `.github/workflows/ci.yml` 当前输出流原检查：退出 1、16 个命中，见 R20。
5. 第二轮追踪 Job 提交/失败/发布/下载、插件启动/执行/停止、SDK 准备/协议/回执，补责任和规则变化地图；
   补读 ExecutionV3Codec、Acoustic SectionCodec/Proto 及相关消费者，新增 R21–R25。
6. `g++ -std=c++17 -Wall -Wextra -Werror -Isrc/platform/master -Isrc/platform -o build/verification/readability-20261005/CompletionFactProbe build/verification/readability-20261005/CompletionFactProbe.cpp src/platform/master/Job/JobTable.cpp src/platform/common/Execution/ExecutionContract.cpp`：退出 0。
   执行 `build/verification/readability-20261005/CompletionFactProbe`：退出 0，观察到 R21 的状态层事实丢失。
7. 报告原代码摘录与当前源码行段逐项比对，文档相对链接、UTF-8/LF、占位符及 `git diff --check` 检查。

除上述两个当前源文件的独立诊断编译，本次没有运行正式业务构建、CTest、Sanitizer、数值重放、部署或发布。
各问题的“验收”是实施时需要执行的检查，
不是本次通过结果；历史 verification 记录也没有被当作当前通过证据。

细读覆盖：平台 JobTable/Registry/Service/Executor、Worker 目录与 Client、TaskService/Admission、
MasterSession、ExecutionContract、描述/配置、相关 App 装配；Plugin Runtime/注册/身份/RPC/宿主；
两个具体插件与 Standalone；Environment 的 DatasetSpec/Reader/Sampling；SDK Client/JobClient/
Planner/Assembler/Preparation；声学合同/SectionSolve 的输入、预算、后处理及 Engine Trace/Step/
SoundSpeed/VerticalArray/Pchip；全部公开 SDK 头。

测试细读集中在相关生命周期、回调尾部、容量边界、零分配、ABI 输出异常、回执关联、安装回滚与脚本选择
合同；其余做结构/名称与调用检索。HttpGateway/Server、RuntimeDb、部分基础工具/配置仅作相关路径抽查；
Engine Influence/Boundary/Attenuation/Interpolation/Spline 与全部 transport/system/reference/diagnostics
测试未逐行完整审查。没有因为整个目录参与枚举就宣称其每行都被验证。

| 尚未完整覆盖的区域 | 当前做到了什么 | 仍不能得出的结论 |
|---|---|---|
| HttpServer 并发监听/关闭、全部 HTTP 适配分支 | 主提交/查询/下载相关路径与消费者抽查 | 所有连接竞争与关闭次序都正确或易懂 |
| RuntimeDb 全部事务/失败恢复、基础工具与配置 | 与调度权威隔离、投影及现行配置路径抽查 | 全部数据恢复/配置组合均完成语义审查 |
| Engine Influence/Boundary/Attenuation/Interpolation/Spline | 目录/接口/来源检索；PCHIP 相关处定向读取 | 所有公式、物理模式及边界含义均局部可理解 |
| 全部 transport/system/reference/diagnostics 测试 | 重点行为及篡改/竞争用例细读，其余结构检索 | 所有测试断言都独立、完整，或本次全部通过 |
| OS、网络、brpc 内部及真实故障时序 | 依据本仓请求/回调/资源协议做静态推导；R21 纯状态诊断 | 全进程并发故障已复现或排除 |
| 新标准在后续开发中的效果 | AGENTS/文档接入，补完整行为审查规则 | 团队已执行、未来代码不会再次产生这些问题 |

这些区域需要后续按具体风险/业务行为继续审查，不能因本轮清单关闭而标成通过。
剩余事项：25 项生产建议未实施；R01 未复现；R21 Registry/真实 RPC 交错未复现；R22 未运行 SDK 超限样例；
R20 仅复验单条 CI 检查；完整语义审查范围和生产整改均未关闭。后续以行为及证据验收，重新审查可能产生新发现。
