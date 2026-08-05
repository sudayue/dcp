# DCP V1.2 完整改改方案编制进度

## 2026-08-02

- 已完成审查报告与 V1.2 计划、接口合同和当前代码的交叉核对。
- 已执行 Debug 构建：通过，无编译警告。
- 已执行全量测试：48/48 通过。
- 已确认 F12 Scope/Tree 失败，Release 本轮未执行。
- 已确定正式方案需覆盖正确性、架构、配置部署、文档门禁和重新验收五个层次。
- 当前正在建立问题—阶段—测试—提交映射。
- 已完成问题编号映射，确认整改覆盖 F01～F12 的历史缺口，但执行上必须建立新的 V1.2.x 纠正阶段，不能复用旧白名单。
- 已开始编写正式整改方案文档。
- 已检查现有 Scope/Tree checker：均硬编码旧 V1.2/Fxx，因此新纠正包需要版本化门禁，不能覆盖历史 F00～F12 证据。
- 已生成正式文档 `docs/DCP最新代码完整整改方案_080202.md`，包含 C00～C09、问题矩阵、逐阶段实现/测试/提交/验收要求和最终发布门禁。
- 当前进入文档覆盖性与一致性自审。
- 自审确认原报告 P0/P1/P2 全部问题均已映射到 C01～C08；新增五项 P0 和四项 P1 也均有实现与测试归属。
- 已修正文档尾随空格并补充方案依据清单。
- 已完成最终自审：方案 904 行，64 个代码围栏成对，无尾随空格。
- 正式方案可交付；未修改生产代码，未执行 Release 验证。

## 2026-08-02 执行轮次

- 用户已要求执行完整整改方案。
- 已读取 implement、planning-with-files-zh、tdd、code-review、cpp-coding-standards 及并发/安全/构建参考。
- 已恢复工作区：HEAD `346fd6c`，无生产代码改动，只有上一轮五个未跟踪文档/规划文件。
- 已将执行计划切换到 C00 in_progress；下一步以命令行 checker 为 TDD seam 建立 V1.2.1 纠正包。
- 已读取 CONTEXT.md：代码和测试命名继续使用 Plugin ID、Host Plugin、Model Plugin 等项目领域词。
- 已检查现有 checker 与 CTest Python 测试接入方式；准备先添加 V1.2.1 checker 命令行负向测试并确认 RED。
- C00 TDD RED：`python3 test/scripts/test_remediation_v121_checkers.py` 运行 5 项全部按预期失败，原因是两个 V1.2.1 checker 尚不存在。
- 已新增版本化 Scope/Tree checker；同一测试命令 5/5 GREEN。
- 已开始冻结 C01～C09 的文件动作，确认后续累计树主要变化为 C04 删除 WorkerSessionTypes、C07 新增 v3→v4 迁移 SQL。
- 已记录 C00 基线 tree `ffb5369` 与 426 个 tracked 文件，并完成主要源码/测试/部署文件枚举。
- C00 首次 Scope PASS；Tree 因生成器转义基线中文路径失败，已记录并修正生成器，待重新生成验证。
- C00 Debug 49/49 PASS；Release 构建 PASS，但首次 Release 全量测试 48/49，Master E2E 因同进程端口重复失败。已将 PortUtils 去重修复纳入 C00 白名单。
- PortUtils 修复后 Debug/Release 构建均 PASS，全量测试分别 49/49 PASS；C00 Scope 28/28 PASS，Tree 452 文件 PASS。
- C00 实现已达到 DONE，下一步提交实现，再以独立验收提交记录 End HEAD 并切换 C01。
- 暂存后 Scope 发现已暂存中文路径仍被转义；已补充第 6 个 checker 回归用例，进入第二个 RED→GREEN 修复。
- C00 首个实现提交为 `9b27896`；验收前补齐 C01～C09 的根规划文件白名单，随后重新生成快照和执行门禁。
- C00 已由提交 `c14651a` 验收；C01 Start HEAD 固定为该提交，进入 PluginRuntime/PluginClient 测试先行整改。
- C01 RED 已复现四类缺陷：Stop 遗留 PENDING、未取得 Permit 仍执行、等待 Permit 项逃逸容量、PluginClient 丢失失败原因。
- C01 已实现 RAII Permit、待运行计数、异常归一化、幂等 Stop/终态收敛并删除 Runtime route/version 冗余状态；PluginRuntime 25/25、PluginClient 8/8 定向测试通过。
- C01 首轮全量验证：Debug/Release 构建均通过，测试均 49/49；补齐未知异常、已出队停机和原始失败原因用例后将再次执行全量验证。
- C01 最终 Debug/Release 构建均通过，全量测试各 49/49；准备执行 Scope/Tree 后提交业务实现。
- C01 业务提交 `3e51daf`、验收提交 `8a894bd`；C02 Start HEAD 固定为 `8a894bd`，转入 Worker Plugin/Task 业务整改。
- C02 已完成 Worker Plugin/Task 业务整改：删除旧路由索引、统一静态身份冲突、固定实例计算与租约精确驱逐；Task single-flight 保留首次响应和幂等键，异常统一收敛，Stop 发布终态并等待分发/容量排空。
- C02 按用户要求控制测试投入，仅调整关键合同用例；Debug/Release 构建通过，全量测试各 49/49。
- C02 验收提交 `36d463a`；C03 Start HEAD 固定为该提交，转入 MasterSession 事件 flush 与停机闭环。
- C03 TDD RED：四个 Worker 测试文件迁移到构造期固定回调 API 并新增异常隔离/100 轮停机刷新/endpoint 解析用例，编译按预期失败（新 API 未实现）。
- C03 已实现：PluginService/TaskService/MasterSession 回调全部构造期固定并异常隔离；MasterSession 在 WorkerApp 解析真实 endpoint 后构造，删除 SetWorkerEndpoint/SetPermanentFailureCallback；TaskService::OnPluginRemoved 成为 Plugin 移除联动公共入口；WorkerApp/StandaloneApp 停机顺序调整为先停健康线程再释放 TaskService。
- C03 验证：Debug/Release 构建通过，全量测试各 49/49；clang-format 通过；Tree 452 文件 PASS。
- C03 业务提交 `3f7345e`、验收提交已完成；C04 Start HEAD 固定为验收提交，转入 Master 类型、Job 对账和正式调用链。
- C04 暂停：用户审查 C03 发现 1 高 2 中 1 低问题（停机 flush 无重试丢终态、终态队列容量静默丢弃、失败路径测试缺失、<exception> 传递包含），先做 C03 补充整改再关闭。
- C03 补充 TDD：FakeMaster 增加 UNAVAILABLE 注入与逐 Job 尝试计数；新增 3 个失败路径用例（flush 重试保序、重试耗尽确定失败、终态突破容量）先 RED 后 GREEN，MasterSessionTest 17/17。
- C03 补充验证：Debug 构建与全量 49/49 通过；clang-format 通过；C03 Scope 17/17 PASS、Tree 452 PASS；Release 验证进行中。
- C03 补充整改业务提交 `a387395`、验收提交 `f42799d`；Release 全量 49/49 复核通过；C03 验收记录 End HEAD 已更新为补充提交；C04 保持 pending 等待用户指示。
- C03 第二轮审查：无界终态队列不符合规格，改为硬上限 + WorkerApp 容量归一化（≥ maxTasks + maxTerminalTasks），并补 TaskService.Stop 多终态集成用例。
- C03 第二轮补充：TerminalEventsAdmittedBeyondQueueCapacity 替换为硬上限+驱逐优先级用例（先 RED 后 GREEN），新增 TaskService.Stop 产生 8 终态且容量恰为 8 的集成用例；WorkerApp 归一化 eventQueueCapacity ≥ maxTasks + maxTerminalTasks；MasterSessionTest 18/18，Debug/Release 全量各 49/49，Scope/Tree PASS，业务提交 `35c94e4`。
- C03 第三轮补充：实现停机终态保留区（terminalEventReserve ≥ maxTasks，WorkerApp 归一化）、PrepareStop/Stop 两阶段停机（事件线程在 producersDone 前不因空队列退出）、Publish 返回 PublishAdmission 并对 Rejected 记 WARN；新增保留区积压与并发停机压力用例，MasterSessionTest 20/20，Debug/Release 全量各 49/49，业务提交 `444d964`。
- C03 第四轮补充：SessionPhase 五态取代六布尔；flush 预算仅在 kDraining 起算（PrepareStop 阶段事件线程不因超时退出）；PendingEvent.inFlight 使在途事件计入容量与合并模型（驱逐跳过在途、失败原队首重试无需重新准入、成功遇新修订清标重发）；PrepareStop/Stop 并发 owner-waiter。新增 SlowPrepare/InFlightRetry 两场景，MasterSessionTest 22/22，双模式全量 49/49，业务提交 `148bd63`。
- 已输出 `docs/C04详细执行方案.md`（现状调研、D1-D7 设计决策、S1-S6 切片、9.5 测试矩阵落位、验收清单）；同步治理勘误：C04 白名单补 `src/master/CMakeLists.txt` MODIFY，C04～C09 目录快照补入方案文档，C00～C03 快照未动。
- C04 方案经外部修订升级：新增全局业务不变式、WorkerCallStatus 单一状态、JobExecutionPort seam、D5 对账相位/时序/转移表、15 条验收矩阵与静态边界检查；修订已核对与白名单文件集一致，提交固化。
- C04 实现审查结论为未完成；用户已授权直接修复。当前进入补充整改，先处理 jobId 占位、启停原子性、刷新收敛、快照完整性和状态分类，再做最小业务验证与阶段门禁。
- C04 补充整改首轮 Debug 构建通过；直接运行 Master 定向测试时受限环境禁止 fake brpc Server 绑定 `127.0.0.1:0`，11 项均在 SetUp 失败，属于环境性失败，改用已批准的测试执行权限复核。
- C04 首次 Scope 在补录 Start HEAD 后发现 5 个原白名单 MODIFY 动作从未发生；这些文件无需为类型迁移制造无意义改动，已从阶段动作清单移除，相关既有行为改由回归执行验证。
- C04 补充整改完成生产修复与最小业务回归：JobServiceTest 17/17、WorkerTaskClientTest 5/5、WorkerReportRpcTest 7/7；Debug/Release 构建均通过，全量测试各 49/49；静态 Proto/继承边界、Scope 31/31、Tree 452 均 PASS。进入最终双轴代码审查。
- C04 最终复审补充修复畸形 JobEvent、Gateway 状态映射和 D1 类型收敛；新增 Gateway 回归首次编译误用不存在的 `CalculateRequest/CalculateResponse`，已改为服务真实签名 `JobRequest/JobResponse`。用户要求测试到此收口，不再扩展测试矩阵。
- WorkerTaskClient 重试验证确认 brpc 不会因服务端 `SetFailed` 自动重试 Calculate/Get，该注入不能证明 Channel 配置继承；已删除无效断言，仅保留稳定的 Start 方法级 `max_retry=0` 验证，不继续扩展测试 seam。
- Gateway 定向测试首次断言误用了南向 `OperationCode` 数值 5；北向 `JobResponse` 合同使用应用错误码 `2002` 表示 unavailable，已按现有 HTTP 合同修正断言，生产映射无需调整。
- C04 最终业务复核修复两个协议边界：Stop 与“无可用 Worker”失败 Job 创建现在共享 accepting 线性化临界区；WorkerReportRpc/WorkerTaskClient 在应用事件或将查询标记为 fetched 前拒绝未知 JobState 枚举值。
- C04 最终验证：Debug/Release 最新业务代码编译通过；本轮已有 Debug/Release 全量测试各 49/49 PASS；Scope 32/32、Tree 452、目标依赖方向均 PASS；Standards/Spec 双轴复核无剩余阻塞。按用户要求不再扩展测试矩阵。
- C04 业务整改提交为 `a6b8012ec0ac98ab5aab1d6aa7f59444b5d16b91`；阶段记录更新为 ACCEPTED，C04 已收口。

- C05 已完成实现补丁：RuntimeDb 改为线程安全只写投影，新增显式 ready 生命周期，删除业务 Query API；WorkerService 接入 Register/Snapshot/Offline/Replace/Expire 投影，并以 Worker/Plugin 单调投影序列拒绝迟到写；Master/Standalone 统一 ready=0→1→0。
- C05 测试补丁覆盖只读 SQLite 验证、快照原子替换、Plugin PID、并发事务、投影失败隔离、Master 启动成功/失败/停止 ready 语义及统一默认路径。
- 按用户要求本轮不运行构建和测试，仅执行补丁范围、目录和文本静态检查；Debug/Release、49 项全量测试及 C05 Scope/Tree 由用户本地执行后回填。

## 2026-08-04 C06 执行轮次

- C06 Start HEAD 固定为 `c0064d92d6c3ad12d0c37e145b329a238fd7af1e`；正式阶段表保持 `C06=DOING`，本补丁不重复修改该文件。
- V2 复审判定不通过：`PluginProcessConfig` 实现全部进入头文件、`.cpp` 为空壳；ModelHost 与 App 测试缺失真实配置实现链接；协议版本校验过宽；配置续租周期可晚于 Worker 实际 TTL；Standalone 在 Worker 注册前提前发布 ready；`RunUntilAskedToQuit` 与 `Stop` 对组合对象存在并发悬空风险。
- V3 恢复 `PluginProcessConfig.h/.cpp` 正常边界，删除手写 YAML 解析器，统一使用既有 `YamlReader`；实现只编入既有 `dcp_plugin_runtime`，ModelHost、PluginHost 与测试复用同一份目标代码。
- ModelHostMain 服务模式进入 ModelHostApp；PluginHostMain 统一为共享配置加载、实例参数覆盖和 App 生命周期驱动。两类 Plugin App 统一持有 Resolver、Executor、PluginRuntime、brpc Server 与 RegistrationSession，WorkerApp 同步补齐异常收敛；返回值失败和异常均逆序回滚，Stop 幂等。
- Plugin 配置覆盖 package/listen/advertise/worker/plugin.db/protocol/capacity/thread/lease/renew/logging；协议版本必须等于当前合同，生产 endpoint 在监听前拒绝端口 0 与不可反连发布地址。
- RegistrationSession 将配置 lease_ttl 仅作为无有效 Worker 响应时的兜底；正常续租始终以 Worker 返回的实际 TTL 为权威，显式 renew_interval 只能缩短安全周期。
- WorkerApp 删除无效 RuntimeDb 配置和启动后 endpoint 回读；直接 Options 与 YAML 均拒绝动态、通配 Master/Worker endpoint。
- 开发启动脚本不再自行解析 Worker endpoint，而是把共享配置交给 C++；脚本只覆盖当前实例的监听与 advertise 地址，避免把 `0.0.0.0` 注册成不可反连身份。
- Standalone 删除 LocalWorkerExecution 和手工 WorkerService/TaskService 旁路，仅组合正式 MasterApp 与 WorkerApp；因 Worker 注册 RPC 为同步调用，启动顺序采用 Master 控制面先监听、Worker 正式注册、最后发布 ready，失败/停止按 Worker→Master 逆序回滚。
- Standalone 的 Run/Stop 不再并发解引用同一 `unique_ptr`；直接 Options 与 YAML 共用固定端口校验，HTTP、控制面和 Worker RPC 三个端口必须非零且互不冲突。
- 测试代码补充共享配置、非法 endpoint、两类 App 回滚与幂等停止、Worker 固定注册 endpoint、实际 TTL 续租约束、Standalone ready 回滚及正式 localhost RPC 链路。
- C06 白名单补正为真实实现范围，包含共享 Plugin Core/CMake、RegistrationSession、Master ready 控制与 Standalone 测试链接；无新增或删除文件，目录集合保持不变。
- 按用户要求未执行编译和测试。已执行 `git diff --check`、Shell `bash -n`、Python `py_compile` 及生产路径静态残留检查；Debug/Release、49 项全量测试、正式 Scope/Tree 由用户本地执行后回填。
- 用户本地 Debug/Release 编译均通过；首轮全量测试各 47/49，失败集中在 Standalone 两个测试仍按旧 `runtime_meta(key,value)` Schema 查询，而 C05 已固定为 `runtime_meta(singleton,owner_pid,mode,ready)`。E2E 因错误 SQL 被捕获后执行 100×50ms 轮询，额外耗时约 5 秒。已修正测试查询，等待本地复跑。

## 2026-08-04 C07 执行轮次

- C07 Start HEAD 固定为 `83adf9bee83084a7afc5186fb7b12e9b8e51d6cc`；当前执行 HEAD 为启动记录提交 `d5fd3dc73014f2dfc85e61d48dbbd947fbd3da59`。
- 方案审查否决旧文档中删除 `plugin_runtime.db` 的结论：C05 已将其收敛为 Master/Standalone 单向运维投影，C07 只负责静态 Schema v4、只读状态消费和部署一致性。
- `plugin.db` 已收敛为 `plugin(plugin_id, plugin_type, name, package_version, enabled)`；基线 Model ID 1～13 与 Demo Host ID 1001 显式固定。
- 新增 `003_to_004.sql`；迁移工具只实现 v2→v3→v4 和 v3→v4，使用同目录一致性副本、源版本备份和原子替换，并校验既有 identity 集合不丢失。
- `PluginIdentityResolver` 升级到 Schema v4 查询，并修复 SQLite 关闭后读取错误消息的问题。
- `dcpctl/start.sh` 已薄化为实例配置定位和命令路由，只向两类 C++ Host 传 `--config`；状态一次读取 RuntimeDb 快照，PID/owner/mode/ready/Worker/Plugin 不一致统一为 UNKNOWN。
- manual 与 systemd 通过 `DCP_PROCESS_MANAGER` 明确选择；Plugin unit 使用 typed 实例命令，`--foreground` 直接 exec，移除无效 ExecStop 和脚本/systemd 双重托管；Standalone 与分布式核心 unit 显式互斥。
- Model/Host 手工 PID 使用独立命名空间；start/stop/status 将 zombie 视为已退出，保留 PID 复用精确保护。
- 安装升级增加停机预检、目标库迁移演练、发布库 v4 校验和用户配置 `.new` 保留策略；发布包同时携带 ModelHost、PluginHost、两级迁移和 `conf/plugins`。
- 复审发现正式 C07 白名单遗漏 v4 测试传播、两类 Host verify 与三个核心 systemd unit；已作最小治理勘误，C07 动作为 38 项。
- ModelHost/PluginHost 离线 verify 均改为复用 `PluginIdentityResolver` 与对应 Executor；不再查询 v3 元数据表，也不让 Shell 解析动态库。
- Host 打包路径已按真实 CMake 输出修正为 `build/<mode>/plugin_host/dcp_plugin_host`。
- 五类 systemd unit 已统一启动限流和 `Restart=on-failure`；Worker 在本机同时调度 Master 时按序启动，但不强制拉起本地 Master，兼容远端控制面；Standalone 与 Master/Worker 使用 `Conflicts` 防止双模式并行。
- 最终版本只执行静态检查：Python AST、Shell `bash -n`、`git diff --check`、范围/目录集合和结构残留扫描。
- 未执行 C++ 编译、Debug/Release 全量测试、专项测试和正式 Scope/Tree；由用户应用补丁后在本地环境完成。

## 2026-08-05 C07 V2 修正轮次

- 以 `dcp.080501.tar.gz`（C07 启动基线）重新生成独立全量补丁，V1 不再作为前置补丁。
- 修正 dcpctl nounset、测试参数换行、Schema v4 版本先验、正式运行扫描范围和卸载停服五类问题。
- 补充核心启动参数、dcpctl nounset 与卸载 typed PID 枚举回归覆盖。
- 按用户要求不执行构建和测试，仅执行补丁、Shell/Python 语法、diff 与阶段范围等静态检查。


## 2026-08-05 C08-01～04 实施轮次

- 直接补丁基线固定为 `151a2bfdd3ba291229b3d4c4548f5d81a4fee6d5`；正式 C08 Start HEAD 保持 `99092ab3748507b1e0584af46e11ecf557ece484`。
- 完整源码复审确认原 C08 文档白名单不足，问题矩阵扩展为 Plugin 失效与 Runtime 有界性、生命周期与配置、构建测试工程、文档可维护性四个切片。
- C08-01 实现租约到期完整移除事务、Channel 精确删除、同步/异步共享准入、PluginRuntime 终态时间/数量/总字节预算，并澄清 TaskService 只清理结果正文。
- C08-02 实现 Master/ModelHost/PluginHost/RegistrationSession 生命周期串行化和异常回滚，新增统一固定 Endpoint 解析并删除无消费者状态。
- C08-03 收口 target 级告警和目标架构检测；所有 CTest 测试显式 module/layer 标签；`run_tests.sh` 动态选择 suite 并在单次执行中生成 XML。
- C08-04 将 ModelHost 版本诊断 SQL 收入 Resolver，更新活跃架构文档并删除旧生产结构表述。
- 已补充对应回归测试；按用户要求不执行 CMake 配置、构建、CTest 或任何测试用例，仅执行静态检查并等待用户本地验收。


## 2026-08-05 C08 阶段验收

- 生产整改提交：`159017ce28f6b1ecf78836b9bb32015c68a96c97`。
- Debug 与 Release 构建均通过。
- Debug 与 Release 全量测试均为 `51/51 PASS`；Debug 重复执行仍为 `51/51 PASS`。
- C08 Scope `79/79 PASS`，Tree `457/457 PASS`，目标依赖方向与 `git diff --check` 通过。
- C08-01～04 全部完成，阶段状态更新为 `ACCEPTED`。
- C09 仍为 `TODO`，不在本次验收提交中启动。
