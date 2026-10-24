# 插件自主并发准入整改实施记录

## 后续整改：简化 RPC 版本维护

本节接续已提交的 `6cbd5ac6`。工作区起始无修改；本轮只简化协议版本机制，不改变插件本地并发及业务能力。
目标：恢复九份普通 `.proto`，固定 `dcp.{common,execution,workflow,task,node}` 命名空间；
删除 Proto 模板展开和 `dcp::rpc` 别名，仅保留单一版本定义生成的版本常量头。
接入合同：插件登记、节点登记和反向探测均校验请求及响应版本，缺失或不相等拒绝，校验早于登记和探测副作用；
心跳、任务消息和节点转发广告不重复携带版本。线上服务名改变，RPC 升至 15，整套同步重编切换。
阶段：先修改合同/接入机制，再同步全部消费者与生成规则，最后完成回归和现行文档。
验收：正确版本接入成功，缺失/高低版本请求和响应明确失败且无目录/租约副作用；
历史版本服务名不可接入；插件/节点会话、任务交付、HTTP 三拓扑、Model 实进程及打包元数据继续工作。
风险：固定服务名不再隔离版本，必须守住全部接入边界；自动生成头不得向纯值目标引入传输依赖。
不涉及 HTTP v4、BTL1、Model ABI、数据库格式、部署和发布；不部署中间状态。
实现已完成：删除九份 Proto 模板、命名空间别名头及模板依赖映射/全局版本属性；
适配层直接使用生成类型，RPC 方法校验直接比较固定全名，不再拼接版本字符串。
版本只位于握手外围，不进入实例广告、业务值或数据库。缺失/高低版本请求在任何登记副作用前拒绝；
调用方也拒绝缺失/错误版本响应。测试证明拒绝不替换已有实例，不触发节点探测；
插件会话版本不匹配期间不发心跳，远端升级后可重新登记恢复；反向探测也覆盖真实 RPC 请求拒绝。
版本定义限制为非零 uint32；临时工程变更同一版本定义后，常量与包元数据更新，九份 Proto 内容及命名空间保持不变。

本轮实际验证（日志均位于 `build/verification/rpc-simplification/`）：

1. `DCP_OFFLINE=1 DCP_BUILD_JOBS=2 ./scripts/build.sh release`：最终通过，正式三个程序均链接成功
   （`build-final.log`）。首轮 `build.log` 暴露旧别名头隐含提供类型声明，已将四个必要前置声明移回
   CombinedTaskRpc/PluginTaskDelivery 自身头文件；`build-retry.log` 正式目标通过。
2. `python3 scripts/run_tests.py release --suite platform --suite plugin_framework --suite model --suite transport
   --suite scripts --suite http-e2e --output-on-failure`：101 项首轮 99 通过（`regression.log`），
   真实 Model 进程 7.87 秒通过。新增节点客户端测试混用 TEST/TEST_F 的套件名已修正；
   临时组件安装的浮点逐字节失败见下方范围外记录。未将本轮首轮记录表述为一次全绿。
3. 使用相同入口按 `run-regression.sh` 中的正则选择登记/节点接入/实例/线上合同、组件安装及声学三拓扑：
   11/11 通过（`recheck.log`）；组件安装 110.40 秒通过，HTTP combined/control_execution/multi_node 均通过。
   最后固定方法名校验及版本 uint32 约束变化后，Proto 生成、目标依赖脚本、身份库/元数据、测试选择脚本、
   TaskInvocationClient 和 TaskRpcBinding 消费者 6/6 通过（`final-contract-tests.log`）。
   测试分配器修正后节点 RPC Release 1/1 通过（`node-final-tests.log`）。
4. 系统/安装/HTTP 回归由 `systemd-run --user --wait --pipe -p Delegate=memory` 提供真实 cgroup，
   使用 `unshare --user --map-current-user --keep-caps --net` 启动独立 loopback 后，
   `setpriv --bounding-set=-all --inh-caps=-all --ambient-caps=-all` 清空能力，EUID 仍为 ss；
   复用 `build/verification/acoustic-concurrency/run_delegated.py` 建立测试预算，不停用宿主已有服务。
5. ASan/UBSan 六个接入消费者首轮 5/6 通过（`asan-build.log`、`asan-tests.log`）。节点 RPC 夹具
   原有 malloc/free 注入遗漏 nothrow new，导致 GTest 启动时 alloc-dealloc-mismatch；补齐配对重载，
   保留故障注入及完整检查，未关闭 alloc_dealloc_mismatch 或新增抑制。修正后该测试 1/1 通过
   （`asan-repair-build.log`、`asan-recheck.log`），六个消费者最终均已通过。
   使用 `ASAN_OPTIONS=detect_leaks=1:halt_on_error=1:strict_string_checks=1`、
   `UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1`，
   `LSAN_OPTIONS=suppressions=/home/ss/workspace/dcp/test/sanitizers/BrpcLeak.supp:print_suppressions=1`；
   `cmake --build build/local-admission-asan --parallel 1 --target` 选择对应六个测试目标，
   `ctest --test-dir build/local-admission-asan --output-on-failure -R` 精确选择对应消费者，最后只复验节点 RPC。
6. LLVM 18 格式检查覆盖本轮 60 个手写 C++ 文件（`format-final.log`），静态分析八个核心 TU 通过
   （`tidy.log`）；最后的方法校验简化单独复检通过（`tidy-final.log`），存在既有提示级诊断。
   `python3 scripts/ci/check-target-dependencies.py --build-dir build/release` 通过（`dependencies.log`）。
   未改变并发同步机制，本轮未运行 TSan；未验证 ARM 实机或性能上限。

范围外发现 P2：安装回归要求相同输入跨插件重启后的 BTL1 正文逐字节一致，首轮两个输出差值分别
为 3.814697265625e-6 和 7.62939453125e-6；头、维度及其余值相同，现场保留在
`build/release/bundle-consumer-htjo8vy3/`，原测试复测通过。未修改的原核 `influence.cpp` 通过
`AtomicAddCpx/AtomicAddReal` 浮点原子累加，调度顺序可能改变舍入，现象与此一致；本轮不宣称按位确定性。
建议独立明确科学数值比较容差或确定性归约要求；已有 HTTP 原核对照使用 1e-3 容差，本轮未放宽安装断言，
未修改任何求解实现。

本轮实现与必要验证均已完成，未提交、部署或发布。旧版本须整套停机升级/回退。

## 目标、范围与验收

插件每个运行时代次以冻结的 `max_running` 独立控制计算活动；初始执行与子调用恢复共用本地额度。
Platform 保留一次执行授权、在途会话信用、任务绑定及 Returned/Drained 跟踪，删除活动许可账本。
公共及内部 RPC 同步升级 v14；HTTP v4、BTL1、Model ABI、数据库格式不变。
保留已有声学命名、默认并发 8、自动分块、H/M 改动；不涉及部署管理、目录迁移、提交或发布。

阶段及依赖：先验证本地门禁和真实尾部；再同批切换宿主、Platform、v14 和消费者；最后集成、
Sanitizer、格式、静态分析及目标依赖验证。中间状态不部署。
验收覆盖本地容量、双插件合计 16、子调用释放/恢复、取消/超时/停止的真实退出、无活动 RPC、
旧版本接入拒绝、领取响应丢失不重复执行、HTTP 三拓扑与临时安装。

风险：恢复与初始启动竞争同一门禁；逻辑回包先于真实尾部；协议破坏性升级须全套停机切换，
旧任务不重放，回退须整套进行。不得使用旧验证记录充当本轮证据。

## 实施与验证

- 起点：`df4797bda903c9cbdac0642300820efd22632d49`；已有 36 个修改文件，差异备份于
  `build/verification/plugin-local-admission/baseline.diff`，不覆盖已有改动。
- 已完成：正式声学/Model 宿主统一使用本地 RuntimeActivity；初始执行及恢复共用冻结容量，注入不一致拒绝。
- 原生业务队列不逐项创建等待线程；本地额度延续至请求预算和完成捕获析构。移除远程启动线程、票号和重试。
  终止清理额度也保留至相同捕获尾部结束，最终专项 `runtime-tail-final.log` 4/4、`asan-tail-tests.log` 4/4 通过。
- RuntimeActivity 和子回复集合改用标准库同步；等待只发生在原生业务线程，通信回调只做短临界区更新。
  仍保留既有 butil UTF-8 边界工具依赖，不扩大重构。
- Platform 删除节点活动上限、实例活动账本及三个 RPC；保留 Claim、绑定/投递确认、取消和 Returned/Drained。
  Job 预取独立固定为 8；HTTP 删除两个活动指标，不用其他计数替代。
- 用户追加要求已落实：`cmake/DcpRpcVersion.cmake` 唯一定义版本，九份 `.proto.in`、稳定命名空间别名和
  构建元数据共用。内部文件/目标不带版本后缀，线上 package/service 仍带版本；旧登记调用在进入处理前失败。
- 现行架构、参考、模块 README 与 AGENTS 入口已同步；数据库格式、HTTP v4、BTL1 和 Model ABI 不变。

## 行为证据

- 正式 PlatformApp + 两个 PluginHostApp，通过执行闸门同时保持 16 个算法，每个峰值 8；第九任务等待并成功。
  输入/结果传输按既有并发边界逐项准备和回传，未放宽生产传输额度。
- 同插件容量 1、跨插件、多父任务恢复、停止时恢复排队及独立清理闸门均通过。
- 新增请求捕获析构阻塞回归，证明逻辑完成后仍持有本地槽；既有非协作算法、超时回包、回调重入、异常、
  队列/输入/内存容量和部分启动/重复 Stop 回归保留。
- descriptor 证明没有活动 RPC；领取响应丢失只查询同一任务。注入 v13 登记服务名，当前登记处理计数为零。
- 版本生成回归在临时副本中仅改一处版本，九份合同的 package/引用及 C++ 别名全部同步；重复模板登记明确失败。

## 实际验证与失败处理

日志均在 `build/verification/plugin-local-admission/`，本记录只使用本轮执行证据。

1. `DCP_OFFLINE=1 DCP_BUILD_JOBS=2 ./scripts/build.sh release`：成功（`final-build.log`）；后续专项按当前源码增量构建。
2. `python3 scripts/run_tests.py release -- --parallel 1 --no-tests=error`：完整选择 122 项，最终全量运行 118 通过、
   4 项失败（`release-final3.log`）。三项为模板迁移后的夹具/文件清单未同步，已修复；另一项定位为下述执行事实竞争。
   `final-recheck.log` 的协议生成、目标守卫、静态目录/版本生成、测试入口及结果流程 5/5 通过；最后业务修复另见第 3 项。
3. `python3 scripts/run_tests.py release --regex '^dcp_platform_(task_node_execution_client|execution_outcome_flow|task_delivery|application_combined_lifecycle)_test$' -- --parallel 1 --no-tests=error`：4/4 通过
   （`continuation-fix-tests.log`）。已完整接收的 Timeout/ExecutionFailed 原有 MayContinue 不再由父 Drained 改写，
   新确定性用例断言原诊断、外部码和执行事实保留，查询数为零；真实不确定发布仍查询原任务，不重发。
4. 最后以真实 cgroup 运行统一执行闸门及声学 HTTP combined/control-execution/multi-node：4/4 通过
   （`http-final.log`）。全量运行中真实 Model 进程 9.42 秒、临时组件安装 123.19 秒通过。
5. ASan/UBSan：Runtime、子调用、统一宿主、Model、声学原核/池/执行器 8/8（`asan-accepted-tests.log`），
   最后新增的节点客户端和错误传播 2/2（`asan-continuation-tests.log`）。保持 detect_leaks/ halt_on_error，
   仅使用现有 `test/sanitizers/BrpcLeak.supp`，没有新增抑制。
6. TSan：本地 ExecutionRuntime 与 ChildCalls 2/2（`tsan-accepted-tests.log`），包含捕获尾部、恢复和清理通道。
   Conan 第三方依赖未重新插桩，此结果不代表完整 brpc 网络栈经过 TSan 验证。
7. LLVM 18 格式检查覆盖 110 个已修改手写文件，静态分析首轮 8 个 TU 及最终相关 TU，实际目标依赖守卫通过；
   精确最终日志见 `format-final.log`、`tidy.log`、`tidy-final.log`、`dependencies-final.log`。

失败与修正保留：

- 早期双插件同时收发触发既有传输容量拒绝；改为用闸门证明计算重叠并有序收发，不改变生产资源额度。
- 首次隔离网络全量运行保留了用户命名空间 capabilities，导致两项 chmod 故障注入失效；最终运行在启动 loopback 后
  用 setpriv 清空全部 capabilities，EUID 保持 1000，两项均通过，没有修改权限测试期望。
- 初始 TSan 无法观察未插桩 bthread 锁；本地门禁及原生等待的子回复集合改用标准库锁后 2/2 通过，未添加抑制。
- 协议集中化期间独立 CMake 夹具路径、模板清单、C++17 string_view 拼接及非模板生成的目录作用域检查均已修复。
- 核对纯执行目标依赖时确认 ExecutorResultPolicy 仍使用 butil UTF-8 工具，因此保留原 brpc 私有依赖；
  不把取消 bthread 锁误当成已消除全部工具依赖。实际依赖扫描曾报告两个声学消费者对象的 Ninja 依赖过期，
  专项重编译后守卫通过（`dependency-consumer-build.log`、`dependencies-final.log`）。
- 全量错误传播曾出现一次 MayContinue 被抹去；单项 30 次、完整错误流程 30 轮未复现。源码审查最终定位
  ConfirmFailedPublication 会对明确业务错误查询并用父 Drained 改写事实，已修复并补充确定性回归。
- 自动审批拒绝广泛字符串改写/整体测试覆盖；后续使用明确逐文件补丁，分模块编译和回归，无未完成权限阻塞。

## 交付边界

本轮无剩余实现事项，未提交、部署或发布。升级/回退须 Platform 与全部插件整套停机切换，旧任务不重放。
现有配置及数据保留，内存/输入/队列/结果/发布额度不足继续明确报错；不扩展远程独立部署和目录布局。


## 后续整改：剩余运维与配置问题（2026-10-24，仓库内完成）

目标：保持 1 control/combined + N execution、本机插件归属及自主并发合同，完成日志轮转、固定目录布局、
未知字段诊断、Model 测试静态阻断和声学安装数值验收修正。非目标：部署宿主服务、提交代码、发布、
重写声学求解算法或宣称十几台机器容量通过。

阶段一涉及 deploy、Platform 默认选项及插件固定路径：运行数据归 data/，日志归 logs/；安装器在旧代退出和
持生命周期锁后迁移整个旧目录，冲突保留两侧并拒绝，文件安装异常逆序恢复。console 以有界字节块捕获，
单文件 50 MiB，另保留五份归档，覆盖没有换行的第三方输出和退出尾部。
阶段二涉及 infra/config 及三个正式入口：校验完整 YAML 字段路径、重复键和映射结构，旧字段明确拒绝；
内部 Options 仍可注入测试策略。Model HTTP 消费者在 optional 缺失时显式返回。
阶段三核对共享求解累加与已有原核数值验收合同，同步安装恢复比较并补损坏/超差负例，随后验证构建、
配置消费者、进程生命周期、临时安装、HTTP 三拓扑、格式及静态分析。

兼容性：RPC/HTTP/数据库格式不变；旧 YAML 不再静默忽略未知字段。既有配置原文不由安装器猜测改写，
升级前按示例更新已移除字段；Model 继续要求实例 YAML。验收必须报告实际失败及复测，不用历史结果代替。
真实跨机规模压测、ARM 和宿主部署保留为环境验收项。


完成结果：上述三阶段已实现。回归按测试名汇总最终 115/115，监督器最终 53/53；
真实临时安装覆盖旧目录迁移、运行就绪、静态身份和结果索引保留、角色切换、Model 导入、卸载重装及 purge。
文件迁移失败/冲突/活动进程/链接负例、无换行二进制轮转、写盘失败排空与创建取消满管道均有回归。
ModelProcessTest 的 optional 静态阻断已消除。安装恢复不再误用逐字节比较，共用现有原核 1e-3 dB 数值边界，
并严格拒绝 BTL1 损坏、NaN、维度变化和超差。没有改求解器或消除原核浮点累加交错。

剩余事项仅为目标环境验收：未部署宿主 /opt/dcp、未进行十几台机器实网容量压测、ARM 或真实容器运行；
本轮未提交或发布。旧配置需按示例删除已移除字段，数据升级必须使用完整安装事务，不能仅替换程序。
实际命令、失败处理和日志见 docs/verification.md 的 2026-10-24 章节。

## 后续整改：执行与运维链路优化

本轮在已有工作区改动之上，整改启动自动预检、命令内配置读取、有效配置搬运、FIFO 调度与投影重复写入。
实施基线与未跟踪文件保存在 build/verification/execution-ops-optimization/baseline*，不将原有路径、日志及
配置键校验改动归为本轮新增。目标是减少重复流程，非目标为协议升版、部署、提交或算法数值变更。
新任务与父任务恢复按统一 FIFO 分配；RuntimeActivity 保持唯一额度账本，队列、会话、内存、完成和真实退出
仍分别保留。执行配置共享不可变所有权，投影比较真实内容并保留每秒核验和失败重试。
验收覆盖独立十六任务、父子调用、恢复顺序、尾部、异常、停止、投影事务、状态调用次数及正式安装链。
本轮命令、失败修复和最终结果将在验证记录补充；不沿用旧测试结果作为当前通过证据。

### 配置读取策略更正（用户确认）

移除 YamlReader::ValidateKeys 及 Platform、声学、Model 入口的字段白名单；只读取支持字段，
其余键（包括已移除字段）直接忽略。必填、类型和实际业务范围校验仍由对应读取与接纳入口维护。
本节取代上文未知字段拒绝策略，不增加第二份配置字段清单。


### 执行与运维链路优化完成记录

五项实现均已落地：移除启动自动 verify、命令内复用发现与描述、共享不可变实例配置、统一首次与恢复 FIFO、
内容未变时仅刷新投影元数据。用户追加要求已落实：删除 ValidateKeys 白名单，快照相等归入各自 operator==。
正式双插件各八任务、队列边界、子调用、回调与捕获尾部、取消停止、投影恢复及安装链均通过本轮正式回归。
验证期间修复创建取消早于资源组入组的进程泄漏，增加确定性回归，没有通过放宽时限规避。

最终正式构建成功；platform/plugin_framework/model/scripts/fast_acoustic/http-e2e/infra 合并选择 115/115；
ASan/UBSan 五目标通过，TSan 本地 runtime/child_calls 两目标及停止恢复一个用例通过。
LLVM 18 格式、相关生产单元分析及实际目标依赖检查通过，日志统一保存在
build/verification/execution-ops-optimization/。实际命令、失败及复验见 docs/verification.md 的本轮章节。
完整 brpc 链路 TSan 未获通过证据；投影跨进程 TSan 受多线程 fork 限制，未掩盖或归零。
线程创建失败路径静态核对，未注入系统线程耗尽；跨机规模、ARM 与宿主部署仍属未执行范围。
实现事项已完成，本轮未提交、部署或发布。
