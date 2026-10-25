# 参数、结果与进程内存管理整改

> 历史说明：本文涉及的进程/单任务内存预算、估算及原资源控制模块已退役，现由并发与业务容量限制替代；相关旧结果不作为当前实现的验收证据。

## 目标与边界

落实已批准的热数据驻留、统一进程预算与跨重启结果留存。每个 Platform/插件进程显式提供
系统上限 H、受管预算 M，满足 0 < M < H；Model 另声明单次工作预算 W。生产启动必须具备
cgroup v2 委派。北向输入仍为 4 MiB，HTTP Content-Length、内部 v13 与 Model ABI 不变。
输入按运行/下一批/远期排队决定驻留，消费结束直接回收；最终结果默认保留一小时，重启不重算期限，
不恢复任务、不增加下载 API。保留开始实施时的第三方复用等并行改动，不部署、不自动提交。

## 审查依据

- 文件输入接收与物化向同一输入账重复收费，默认 64 MiB 总额使内部大于 32 MiB 的文件无法启动。
- HTTP、输入、子结果、工作、快照和目录分别计费；逻辑输入长度、磁盘字节与实际内存未分清。
- 作者输入借用覆盖整个 Execute，不能在暂停时擅自释放；子调用整批预留延续到慢结果尾部。
- PayloadReceiver 固定 64 KiB 决定驻留；控制端排队正文始终在内存，没有下一批预取。
- HTTP 完整读取结果后发送，必须保留至少一份最大结果的可兑现发送空间。
- FileStore 析构和启动会清理旧文件，TTL 仅在内存 JobTable，缺少持久权威。

## 实施阶段与验收门槛

1. **预算与所有权**：一进程一份 MemoryBudget，可移动租约拆分/合并/转交；真实正文跟租约移动，
   逻辑/磁盘额度独立；修复双算，作者请求支持 Input/ReleaseInput，FA 与 Model 消费者同步迁移。
   cgroup 在业务 exec 前生效，watchdog 独立叶，verify 同样受限。配置不足不能声明不可兑现能力。
2. **热度管理**：复用 Payload、接收事务和原队列；热输入直驻内存、下一批有界预取、冷输入原子落盘，
   借用期间 pin；预取和快照不得挤占运行/恢复/发送保底。文件和正文按实际使用尾部释放。
3. **持久留存**：FileStore 区分临时与持久，SQLite 独立结果索引；文件提交、索引提交、Job 成功依次发生。
   精确对象撤销不能被迟到提交复活。持久 pending_delete、旧租约尾部、物理删除与额度回收依次发生。
   恢复只重建文件、原 UTC 到期值和容量，索引损坏或无索引非空旧目录保留文件并拒绝启动。
4. **统一验证**：七个 C++ 套件和脚本、真实 cgroup、ASan/UBSan、格式、目标依赖与现行文档。

必测：32 MiB/32 MiB+1/60 MiB 输入；热大/冷小；父子内存不足明确失败；慢发送与取消/停止；
租约转移与消费释放；正常重启与 SIGKILL 提交断点；过期不顺延；索引/磁盘/删除故障；
恢复量超新配额及 10000 条持久条目上限。仅模拟 cgroup 不算硬边界验证通过。

## 实现与所有权

| 范围 | 当前实现 |
|---|---|
| 进程预算 | `infra/memory` 的单一 `MemoryBudget` 在同一锁内维护总额、普通额度、保护区和峰值。可移动 `MemoryLease` 支持缩放、拆分、合并和归属复核；预算对象消失不使存活租约失效。combined 共用一份账。 |
| HTTP → Job → Payload | 接收前按字符串分配包络申请，收齐后按 capacity 收缩；原文和租约一起移动。拒绝外来账或不足额租约。原 HTTP 256 MiB 仅限制逻辑输入，输出不重复占该局部额度。最终结果完整读入 M 的关键发送空间，IOBuf 最后引用持有正文、文件和许可。 |
| 执行 | 文件长度只计逻辑输入和磁盘，物化后已有输入租约抵扣执行包络，不重新计同一份输入。Model 预留 `W + 输入 + 2 × 最大结果`，覆盖 ABI 输出与字符串短暂并存；声学 256 MiB 包络包含原文、DOM、求解和编码。 |
| 作者资源 | `PluginExecutionRequest::ReleaseInput()` 销毁原缓冲后归还租约，声学解析/快照交付后消费、Model 在 ABI 返回后消费。Context 的 `ReduceWorkingMemoryTo` 只缩减当前工作及候选结果，不触碰原文账；声学原核临时工作退出后、编码前缩至剩余 DOM、TL 场与完整编码。返回时仅最终正文租约继续存活。 |
| 失败结果 | 在执行包络仍活时规范化结果。超限诊断用 swap 真正销毁，短正文但过大 capacity 的诊断/消息压紧为有限元数据，避免空字符串赋值保留大堆缓冲。 |
| 热度与预取 | 复用既有队列和 Payload；热接收可直接驻留，大热/小冷不再由 64 KiB 划分。下一轮不超过可启动并发的输入升温，远期完整落盘后退内存。预取/快照使用普通余量，失败保留正文；预取异常不能中断派发。取消保留 Run/输入锁到实际读取结束。 |
| 子调用 | 输入按项转交，不延长整批输入计费。惰性结果逐项消费释放，普通完整 Call 结果是纯业务值，其租约保守保留至父 Execute 返回，避免作者仍持有正文时提前退额。父活跃工作继续计费；不足时明确失败，没有父子相互等待内存的环。 |
| 目录与通信 | 目录暂存、冻结快照、旧快照读取尾部及 Report 序列化使用同一 M。Stream 复用 brpc IOBuf 块及 append_user_data，原内存正文没有第二份完整复制；文件逐块读写计费。框架缓冲等由 H-M 承担，不将 M 称为 RSS。 |
| 系统边界 | systemd 使用原生 memory 委派；manual 必填可写根。单线程内部入口先入独立叶再 exec，PID 不变；H、swap=0、oom.group=1 与祖先上限在启动前核对，verify 同样受限。watchdog 独立于实例 OOM 组，等 populated=0 再回收，重启次数有界。 |
| 持久结果 | FileStore 增加明确留存模式，复用完整写入/长度核对/fsync/原子文件发布。独立 `results.sqlite3` Schema 1 保存精确 token、对象、实际长度、提交/原始到期 UTC 和待删状态；使用 SQLite 原生 `synchronous=EXTRA`。成功可见顺序是文件 → 留存事务 → Job 终态。 |
| 恢复与删除 | 只恢复索引、文件及容量，不恢复 Job。索引损坏、版本不支持、非空目录缺索引，以及未待删文件缺失或长度不符时，保留文件并拒绝接纳。到期先持久标记并拒绝新读；最后读取尾部之后 unlink、目录 fsync、索引删除，最后退额。失败保留待删对象和占用周期重试。旧 token 无法撤销或复活同名新对象。 |

普通额度不能借用运行/必要传输保护区；Platform 控制端额外保护至少一份最大 HTTP 结果。
准入不足拒绝本次执行或读取准备，不以等待内存来维持必然无法前进的父子调用。
预取不会在读取未结束时退额；当前没有独立的、可任意抢占正在读取预取的通用 API。

## 配置、兼容与升级

- Platform 必填 `platform.resources.memory_max_bytes` 和 `managed_memory_bytes`，声学 YAML 为同名平坦字段；Model 导入需显式提供 H/M/W，安装状态按实例持久保存。
- 模板显式选择 Platform H=2 GiB/M=1 GiB、声学 H=1 GiB/M=512 MiB；这是部署示例，不是加载器缺省值。管理员应根据工作负载选择并在真实硬边界中验证。
- 配置必须容纳至少一个已声明最大任务和传输/结果收口空间；缺失、H≤M、W 不可兑现、无 controller/委派权限或祖先更紧均拒绝启动。
- C++ 插件作者接口与宿主需要配套重编译。HTTP v4、内部 v13、Model 外部 ABI 和 BTL1 保持；没有新下载入口，结果留存不代表客户端已经收到成功。
- 无索引非空旧结果目录不能推断原到期时间。管理员先明确迁移或归档，再选择空结果目录；升级工具不以 mtime 猜 TTL，也不删除旧结果。

## 验证与证据

基线差异保存于 `build/verification/payload-memory-retention-20261023/baseline.patch` 和 `baseline-status.txt`。
本轮证据目录为 `build/verification/payload-memory-retention-20261023/`；保留所有初次失败日志，后续通过不改写旧日志。

实现已完成，以下最终复验包含阶段收缩、SQLite EXTRA 与物理删除尾部回归。构建与测试入口使用仓库脚本，
Sanitizer 采用单独构建目录，以 Debug Conan toolchain 配置 `-fsanitize=address,undefined -fno-omit-frame-pointer`。

| 实际命令和范围 | 最终结果 | 证据 |
|---|---|---|
| `DCP_OFFLINE=1 DCP_BUILD_JOBS=3 ./scripts/build.sh debug` / `release` | 两种生产构建通过；随后官方测试入口完整重建受影响消费者 | `build-debug.log`、`build-release.log`、下列两项日志 |
| `python3 scripts/run_tests.py debug --suite contracts --suite infra --suite transport --suite platform --suite plugin_framework --suite model --suite fast_acoustic -- --parallel 3 --timeout 90` | **103/103**，101.20 秒，无跳过 | `tests-cpp-last-debug.log` |
| 同范围 `run_tests.py release` | **103/103**，95.46 秒，无跳过 | `tests-cpp-last-release.log` |
| `test/scripts/run_cgroup_tests.py --user ss -- ...` 实际委派内核环境 | 上述进程场景在真实 UUID 子树运行；资源边界专项 **14/14** | `../payload-memory-retention/cgroup/real-cgroup.log` 及两项全套日志 |
| ASan/UBSan 精确选择 infra memory/payload、runtime/child/snapshot、Job store/executor、HTTP、Stream/direct delivery、FA executor | **11/11**，16.07 秒；启用 leak 检查，仅复用既有精确 brpc suppression | `asan-selection.json`、`asan-build-last.log`、`asan-build-confirm.log`、`asan-tests-last.log` |
| `python3 scripts/verify.py format <146 个改动 C++ 文件>`；24 个 Python AST、2 个 shell `bash -n` | 通过，包含组合工作区文件，不全部归为本轮新增 | `quality-selection.json`、`format-delivery.log` |
| 11 个生产单元 tidy；最终变化的 FileStore、ResultPolicy、Runtime、Context、FA 再复查 | 通过；复杂度、必要拥有参数、既有命名等提示保留，不为指标拆分或关闭告警 | `tidy.log`、`tidy-last.log` |
| Debug/Release `python3 scripts/ci/check-target-dependencies.py --build-dir build/<mode>`；守卫回归 | 两配置通过；新 MemoryBudget 列入技术基础目标，守卫 **44/44** | `dependencies-complete-*.log`、`target-dependencies-regressions-last.log` |

两种正式全套由 root 测试入口仅创建独占委派子树，再以 ss 运行测试；不修改宿主安装或服务。
额外检查七个关键回归单元 tidy，首轮在其中五个单元发现 62 个阻断，记录于 `tidy-tests.log`。
GTest 的隐式 bool 断言未建立 optional 分析不变量，最终改为明确 `has_value()` 缺失分支和 fatal 断言，
保留全部行为验证；单纯改 `.value()` 的中间失败日志也保留。
五个修正单元均完整复验通过，证据为 `tidy-test-{memory,payload,retention,runtime}-final.log`、
`tidy-job-executor-test-final.log`；未修改的 HTTP/FA 两个单元首轮没有阻断，不无故重跑。
仅两处合法移后租约查询及一处自定义 delete 的分析器重复释放建模使用精确单行 NOLINT 并解释原因，
没有关闭 optional、生产告警或整文件检查。所有五个修改测试随后重新构建，Debug/Release/ASan 均 **5/5**，
见 `tests-static-complete-{debug,release,asan}.log`；此后没有生产代码变化。

官方 scripts 全套 **16/18**（`tests-scripts-final.log`）。失败为 `dcpctl_output` 原有四个“（本机）”断言及
`component_packages` 末尾同一断言；用 HEAD 五个部署模块及 HEAD 原测试重现相同输出失败，
证据 `build/verification/payload-memory-retention/cgroup/baseline-dcpctl-output.log`。
未通过跳过该断言把官方测试改报通过；官方组件包末尾卸载路径因此未执行。
真实包已覆盖声学三拓扑、HTTP 41 场景、多节点取消/恢复、Model 导入、角色切换。

冻结代码后再次使用官方入口 fresh 打包并验收，仍仅在相同断言失败，149.20 秒（`component-packages-last.log`）。
最终包 SHA-256 为 `9f803f7f91a50c76f39af9d5e86e51c89af78d4f6e2ddaecedaad07f2a972044`。
另以同一包运行独立、被 Git 忽略的诊断副本，仅将已证实的上述单条断言改为告警；其余断言不变，
补验多 Model 显示、默认卸载保留、复装后 purge 及不越外链、全部真实进程退出，通过并清理委派根。
该补验不计入官方通过数；精确单 hunk 与摘要见 `component-tail-diagnostic.diff`、
`component-tail-diagnostic-manifest.json`，结果见 `component-packages-tail-supplement.log`。

正式 HTTP 四并发窗口的实际采样保存于 `concurrent-memory-release.json`。这是小负载并发检查，不是容量压测；
M 为 Platform 的峰值，cgroup 列是全部实例中的最大实测峰值，两者不要求相等：

| 拓扑 | 采样次数 | Platform M 峰值/上限（字节） | 实例 cgroup 最大峰值（字节） | OOM kill |
|---|---|---|---|---|
| combined | 3 | 16215 / 1073741824 | 27439104 | 0 |
| control_execution | 2 | 11402 / 1073741824 | 25579520 | 0 |
| multi_node | 2 | 13449 / 1073741824 | 25882624 | 0 |

32 MiB、32 MiB+1、60 MiB 内部输入、普通额度耗尽仍可启动一个任务、子调用不足明确失败、
快照和冻结目录旧读取尾部均由机制回归覆盖。`final-source-sha256.json` 保存当前源码/配置摘要，
不把其他并行改动归为本轮新增，也不以此替代测试结果。

## 验证边界

- 真实内核测试验证启动前入组、PID、祖先限制、verify、OOM、子进程及看门狗有限重启；模拟目录测试不替代它们。
- 本轮未运行 PID 1 为 systemd 的容器验收；硬边界证据来自真实委派 cgroup 与 manual 看门狗，systemd 单元及入口另有脚本合同测试。
- SIGKILL 验证进程崩溃的提交断点；没有实际断电或介质 fsync 失效实验。EXTRA 的目录同步保证直接来自 SQLite 实现，不能把 SIGKILL 当成断电证明。
- 正式 HTTP 并发窗口采样 Platform 的 M 与各实例 cgroup 指标；插件没有新增遥测 API，其 M 由机制测试验证。目录更新/快照的额度与旧读取尾部另有定向测试，不宣称每种操作都在同一采样时刻重叠。
- 未构造暂停真实文件读取、同时取消预取的确定时序故障；该尾部通过 Run 所有权/InputMutex 审查和既有取消、停止及 Sanitizer 验证。未逐个注入所有 STL 分配故障。
- 未做 ARM 实机验收、部署、发布或自动提交。既有及并行 contracts/第三方复用改动继续保留。

## 追加审查：既有库复用与启动配置归属

本次审查以 `build/verification/payload-reuse-config-20261023/baseline.patch` 为开始快照，
只整改参数、结果、内存和宿主启动路径。此前已完成的 Stream 块复用、原生背压及业务路径复用继续保留，
不把并行节点整改或整个工作区差异归为此次新增。

| 发现及原问题 | 整改与保留行为 |
|---|---|
| SQLite 连接由拥有型裸指针和手写析构释放 | 直接使用 `std::unique_ptr<sqlite3, decltype(&sqlite3_close)>`；打开失败取得的连接也立即交给 RAII。保留 SQLite 原生事务、EXTRA 和 statement 接口，不新增数据库包装层。 |
| FileStore 的 Owns 与 PublicationToken 重复验证同一对象身份 | 删除只返回 bool 的 FileStore/Payload 两层通道；调用者直接消费精确发布 token，避免先判断再取身份。 |
| JobTableOptions 含不参与表状态规则的留存配置 | `resultRetention` 归 JobRegistryOptions，Registry 在启动时校验一次，交给 Store 提交原始 UTC。Table 仅接收提交事实；同时删掉 FindJob 不使用的单调时间参数和多余时钟采样。 |
| HTTP Admission 每请求复制启动额度，ReceiveState 额外保留预算指针 | 并发和输入总额保存在启动创建、尾部共享的 Ingress；单请求 Admission 仅保存已占用责任。正文租约自行保活账本，不再重复保留预算指针。 |
| ChildCallSession 每执行复制固定端口和策略 | Runtime 完成装配后冻结一份 `shared_ptr<const ChildCallOptions>`，会话只持共享所有权；不借用可能提前退出的 Runtime 栈对象。新增禁止端口仿函数再次复制的消费者回归。 |
| Context 构造后重复设置策略，且每任务额外堆分配 | 直接向构造器交付停止能力，任务身份只建立一次。利用 C++17 保证的返回值消除，按值构造不可移动 Context；期限、线程和所选结果上限由 Runtime 设置一次。 |
| Model inspect 混入 H/M/W，前台启动器反向依赖包描述读额度 | inspect 只输出包元数据；新增原生 describe_config，与 verify/run 复用 flags 装配和 PreparePluginInstance，输出实际启动能力。前台入口统一读 describe_config，删除 Model 描述模式参数及 C++ helper 的类型 bool。描述不加载动态库、不生成运行 UUID；verify/run 仍先检查内核边界。 |
| Platform 必要通信保护量在装配和校验各写一份 | 集中为一个启动常量，装配与校验共用；不增加仅转发函数或通用配置框架。 |

节点快照“相等才不申请副本预算”的优化及对应并发代次测试由并行节点整改完成，审查确认后直接保留。
组合编译时还发现并行 Job 内存直接发布分支误把现有 `MemoryBytes()` 当 optional；保留直接发布路径，
按既有 `IsMemory()` 和字符串借用接口修正调用，没有为此迁移整套 Payload API。

### 第三方配置的适用边界

本地核对引用的 brpc 1.18 源码，而非只按配置名推测：

- `Controller::set_progressive_read_timeout_ms` 约束客户端 HTTP 响应的相邻读取等待，不能替代服务端从请求头开始的绝对接收期限。
- `details/http_message.cpp` 的全局 max_body_size 累计检查位于非渐进路径；保留渐进接收时，DCP 必须继续检查完整 HTTP 输入累计 4 MiB，并在头阶段预留共享额度。
- `StreamOptions::max_buf_size` 限制单流远端尚未消费的数据，不能表达整个进程共享 M、跨流工作预留、父子等待前进性或真实尾部释放。继续直接使用 StreamWrite/StreamWait 与 IOBuf 的原生接口。
- MemoryBudget/Lease 维护跨组件资源准入、保护空间及真实所有权；FileStore 维护文件与留存索引提交顺序。这些业务不变量没有对应的 brpc 配置，不以信号量、对象池或新浅包装替代。
- cgroup 和 systemd 继续使用原生 memory controller/委派；仅设置 watchdog 服务 MemoryMax 不能表达各业务进程及其子进程独立的 H 和 OOM 组。

### 启动配置与逐次数据

| 生命周期 | 内容与维护位置 |
|---|---|
| 启动固定 | H/M、Model W、角色、端点、线程、并发/队列/读取容量、快照与留存策略、固定操作能力、通信端口及策略。由 Main/Reader → App/HostGeneration 接纳并装配，不能由业务正文覆写。 |
| 单次调用 | 当前/根任务身份、操作选择、实际正文和长度、父绑定、单调期限、取消事实，以及该次真实占用的正文/工作/发送租约。由对应任务状态维护。 |
| 执行上下文的只读能力 | allowedThreads、maxResultSize 是 Runtime 已接纳能力的只读投影，算法不能按请求增加；W 在每次执行时申请空间，但其值仍是启动配置。 |
| v13 返回的选择合同 | SelectedOperation.max_result_size 告知来源所选实例的固定结果能力，首次绑定后冻结，不是调用方临时覆盖额度。H/M/W 和预算对象不进入线上任务消息。 |
| 持久结果事实 | 每份结果首次提交时持久化的绝对到期 UTC；之后重启、读取或修改启动留存配置均不延长旧结果期限。 |

本次未新增依赖、通用 Manager、配置映射框架或协议字段；HTTP v4、内部 v13 与外部 Model ABI 保持。
新增的 Model `--describe_config` 是本机维护入口；原 inspect 仍接受相同包与静态目录参数。
另修正系统测试的旧同步假设：RuntimeDb 的 ready=true 原本就随下一次完整快照提交，
因此 Start 返回后的首读改为有界等待；不使服务启动依赖非权威投影的写入延迟。
涉及测试的 optional 前置检查使用明确缺失分支，保留后续断言，没有新增静态抑制。

### 本次复验的记录方式

本次证据保存在 `build/verification/payload-reuse-config-20261023/`。官方构建/测试入口继续使用
`scripts/build.sh` 和 `scripts/run_tests.py`；正式进程测试由 `run_cgroup_tests.py --user ss -- ...`
创建独占真实委派子树。Release 七套件 **103/103**，91.45 秒（`tests-release.log`）；
ASan/UBSan **13/13**，26.15 秒（`asan-tests.log`），覆盖原 11 项以及 JobRegistry 和 JobTable，
没有新增 sanitizer 抑制。Release 生产构建为 `build-release-final.log`，Debug 生产构建为
`build-debug-final.log`；两者均退出 0。

十个生产单元及六个测试单元完成完整 TU 静态分析。SQLite/Registry 见 `tidy-storage.log`；
JobTable 与四个存储/任务测试最终复查见 `review-retention/`；Runtime、会话和 HTTP 见
`tidy-runtime.log`、`tidy-http-e2e-final.log`，后者原有的 E2E optional 阻断由
`tidy-http-e2e-optional-fix.log` 关闭；ChildCalls 见 `tidy-child-calls-final.log`。
Model/Platform 配置与原生内存边界四个单元的成功结果记录在工具回执，未补造完整 stdout 日志。
格式、Python AST 和 shell 语法选择包含组合工作区，具体清单见 `quality-selection.json`，
不全部归为本次新增；两配置实际依赖守卫见 `dependencies-debug.log`、`dependencies-release.log`。

初次共享区编译的 protobuf 私有接口错误、并行写入中的构建脚本 EOF、测试的同步 ready 假设、
以及验证调度误将两个构建放进同一 Debug 目录造成的 ranlib 失败均保留原日志。
EOF 发生后当前构建脚本已通过 bash -n，并使用官方入口重新构建；没有回退并行任务的脚本简化。
同一构建目录之后串行使用。脚本初次八项选择中六项通过，两项在并发构建负载下出现短时序失败或超时，
后续结果须按隔离复验记录，不将旧失败改报通过。完整 C++ 与组件包最终结果在现行验证文档中记录。

## 后续独立问题

同文件系统跨 FileStore 的统一磁盘原子预留不在本轮承诺内；保留现有水位检查、错误回滚与独立计费。

- **P1，握手拒绝与取消存在可达竞争窗口**：本次 Debug 全套在 `ExecutionInstanceTest.cpp:392` 的 Relay
  实例失配场景收到 E1003，业务拒绝原因与 NotStarted 事实未按断言交付；同一用例独立重复 20 次通过。
  代码中存在同形可达路径：`TaskRelay::Impl::RejectHandshake` 先进入 kRejected，分类时
  `NodeExecutionService::Task::ClassifyFailure` 摘除失配插件，而尚未提交完成报告；后台
  PollExecution 可观察失配并取消交付，`TaskRelay::Impl::Abort` 没有保护 kRejected，提前关闭上游流。
  `NodeExecutionRpc` 此时还未在 RejectHandshake 返回后写入错误应答；brpc 1.18 的
  `baidu_rpc_protocol.cpp:377-394` 在流已关闭时不附加 stream_settings，吻合日志和 E1003 表现。
  日志未抓取后台线程栈，不能断言本次失败必经该线程，但代码窗口本身成立。
  后续应以摘除回调门控稳定拉开该窗口，验证业务拒绝及未启动事实仍可交付且只通知一次；
  修复应保护已领取的拒绝应答尾部，同时保留总停强制关闭及有界排空。不能用 sleep、放宽错误码
  断言或把原有未启动事实改为未知来掩盖竞争。
  本次没有修改该协议路径；全套失败仍保留，不能宣称整个组合区已无回归。
- **P2，构建接线测试的官方时限不足以完成当前环境的负例配置**：原脚本 32/32 通过但耗时
  198.260 秒，官方 CTest 90 秒超时。超过 120 秒时仍在缺失 Python/GTest 的临时 CMake 配置用例；
  没有保存其临时 ConfigureLog，不能据此断言纯 CPU 负载或网络原因。后续先测量编译器探测与依赖查找
  的具体阶段，再决定改进负例入口或验证时限；本次不靠增加时限报告修复。
