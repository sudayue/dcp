# DCP V1.2 整改方案关键发现

## 当前状态

- 分支：`remediation-v1.2`
- HEAD：`346fd6c914f7055a0e8629d2cae52a14971cf15b`
- Debug 构建通过，无编译警告。
- 全量测试 48/48 通过。
- F12 Scope 与 Tree 均失败；Release 未在本轮执行。
- 审查报告自身当前为未跟踪文件。

## 审查结论

- 原报告 `NOT READY / F12 REOPEN` 结论正确。
- 原列问题绝大多数成立，但报告不完整。
- 报告基准误写为 V1.1，应统一为 V1.2。

## 必须补入的关键问题

1. Master Start RPC 传输未知没有 `kIndeterminate` 和同会话幂等对账，当前直接把 Job 写为 FAILED。
2. PluginRuntime → PluginClient → TaskService 链路丢失异步执行失败原因。
3. TaskService 不同命令同 jobId 返回错误码不符合同，终态幂等记录会提前清理，Stop 缺少完整拒绝新请求语义。
4. PluginRuntime 已出队等待 Permit 的任务不在 queue，原报告 P0-04 的修复标准仍会漏 PENDING 记录。
5. RuntimeDb 写 API 没有接入 WorkerService 的 Register/Snapshot/Offline 生产链路。
6. HttpGateway 仍直接调用 WorkerTaskClient，绕过 JobService。
7. PluginProcessConfig 不完整，ModelHostMain 未统一进入 ModelHostApp。
8. Worker/Plugin 仍支持 `:0` 和启动后动态 endpoint，APP-005 未完成。

## 原报告需改写处

- P1-03：WorkerTaskClient 是可覆写的具体类，不是抽象类。
- P1-05：拆分 callback setter、MasterSession 绑定和动态 endpoint 三类问题。
- P2-03：RuntimeDb status 查询是合同要求；问题是启动配置与业务解析边界未统一。
- P1-10：从“ready 时机不完整”升级为“RuntimeDb 生产投影未接入 + ready 生命周期错误”。

## V1.2 问题编号映射

| 整改主题 | V1.2 问题/阶段 |
|---|---|
| PluginRuntime 停止、Permit、容量和失败传播 | PLUGIN-009、PLUGIN-010 / F03 |
| PluginService 固定依赖和旧兼容 API | WPLUGIN-005、WPLUGIN-012 / F04 |
| Task single-flight、异常、Stop、固定事件处理器 | WTASK-002～006、WTASK-008 / F05 |
| MasterSession 事件 flush 和固定依赖 | WTASK-009～012 / F06 |
| Master 内部类型、具体 WorkerTaskClient、Standalone 正式 RPC | F07、F09 |
| kIndeterminate 与对账 | MASTER-018 / F08 |
| RuntimeDb 权威投影和失败隔离 | PROTO-007、MASTER-014、MASTER-015 / F01、F08 |
| PluginProcessConfig 与固定 endpoint | PLUGIN-012、APP-004、APP-005 / F09、F10 |
| Schema v4 与固定 seed | PLUGIN-004、PLUGIN-015 / F02、F12 |
| 活跃文档、测试 suite 和最终门禁 | GOV-009 / F11、F12 |

## 治理结论

- F12 明文禁止生产代码修改；发现当前问题后应将 F12 置为 BLOCKED。
- 不能直接重用旧 F03～F11 的白名单和 Start HEAD。
- 负责人需先发布 V1.2.x 纠正执行包，包含新 Start HEAD、纠正阶段、文件白名单、目录快照和验收矩阵。
- 修复完成后再开启新的纯验收阶段；该阶段不得包含生产代码修改。
- 当前 Scope checker 将阶段号硬编码为 `F\d{2}`，并固定读取 `docs/remediation/v1.2`；Tree checker也固定读取该目录。
- 为保留历史证据，纠正包不应覆盖旧 F00～F12 行和快照。方案采用 `docs/remediation/v1.2.1`、C00～C09 阶段和版本化纠正 checker；C00 是唯一允许新增纠正治理文件/checker 的阶段。
- C09 为纯验收阶段，复用原 F12 的离线、稳定性、E2E、安装升级和双模式打包矩阵，禁止生产代码变化。

## 执行恢复

- 用户已明确授权执行完整方案并提交当前分支。
- TDD seam 已由正式方案预先约定，无需再次询问：PluginRuntime RPC、TaskService、MasterSession、JobService、RuntimeDb、App/CLI。
- C00 Start HEAD 固定为 `346fd6c914f7055a0e8629d2cae52a14971cf15b`。
- 工作区无生产代码改动；未跟踪文件为审查报告、完整方案和三份规划文件。
- 项目没有 `docs/agents/issue-tracker.md`；最终 code-review 将直接使用完整整改方案作为 Spec，不依赖问题跟踪器。
- C00 checker 的公开测试 seam 是命令行退出码和中文诊断；测试放在 `test/scripts/` 并由 CTest 注册。
- 现有 V1.2 Scope checker 同时校验越界变化和白名单动作是否完成；V1.2.1 必须保留这两个硬门禁。
- C00 目录快照需包含 tracked 与非忽略未跟踪文件；未来阶段只有明确 ADD/DELETE 才改变累计文件集合。
- C01 删除 PluginRuntime 的 route/version 状态会影响 PluginRuntime、ModelHostApp、PluginHostApp、ModelHostMain 及其测试；PluginClient 的 FAILED 错误映射也归入 C01。
- C02 固定 callback 与旧 route API 会影响 PluginDirectory/Service/TaskService 和 Worker 单元测试；Standalone 的本地 callback 路径保留到 C06 删除。
- C04 的确定文件删除是 `src/master/Worker/WorkerSessionTypes.h`；其余目标类型改为采用既有 WorkerTypes/JobTypes。
- C07 的确定新增文件是 v3→v4 迁移 SQL；所有现有 v3 身份、CLI、E2E 和安装测试都需要同步到 v4。
- C00 固定 Git tree 为 `ffb53693c63ae097cd3c2656bfc7fc18a0e3d524`，tracked 文件数为 426。
- 当前迁移目录为 `resources/db/migrations/`，因此 C07 新增文件固定为 `resources/db/migrations/003_to_004.sql`。
- `git ls-tree` 默认会转义中文路径；目录生成器必须显式使用 `-c core.quotePath=false`，否则与 Tree checker 的未转义实际集合不一致。
- Scope 的 `git diff --name-status` 同样必须禁用 quotePath；仅处理 `ls-files --others` 不足以覆盖 staged/committed 中文路径。
- PortUtils 每次释放探针 socket 后可能立即取得相同端口，导致同一 MasterApp 的 HTTP/WorkerReport 自碰撞；C00 采用进程内已分配集合去重，不修改生产端口语义。
- 文件化规划要求根目录 task_plan/findings/progress 持续更新，因此它们是 C01～C09 每阶段的必做 MODIFY，不是白名单外辅助噪声。
- PluginRuntime 原实现将已出队等待 Permit 的异步任务移出 `queue`，却未保留待运行计数，导致其逃逸 `maxRunning + maxQueued` 容量门禁。
- PluginRuntime 的无返回值 `AcquirePermit()` 在 Stop 唤醒后未取得 Permit 也继续执行；Stop 同时直接清空 queue，使已接纳记录永久停在 PENDING。
- `GetExecution` 已用 OK status 表示“记录存在”并把执行失败原因放在 status.message；PluginClient 仅在 NOT_FOUND 时复制 message，因而丢弃 FOUND/FAILED 原因。
- PluginDirectory 的能力和 plugin_id 兼容索引既非权威又会在多实例删除时误清；C02 删除这些索引，所有路由均由 Descriptor 的 kind + plugin_id 生成。
- TaskService 原终态清理会直接擦除 binding，导致幂等键和首次 Start 响应随 retention/数量/字节清理一同丢失；现仅清理结果正文并保留最小终态。
- TaskService 原 Stop 直接 swap 全部 binding，既不发布 `Worker stopping` 终态，也无法等待分发 owner/同步容量退出；C02 改为先发布事件、再释放 Permit 并等待排空。
- 按 instance_id 重新查找后驱逐会误删同名重注册实例；Task 绑定现保存选中时的 endpoint 与 leaseDeadline，并用完整租约令牌精确驱逐。
- C03 现状：MasterSession 停机顺序（快照 join → flush → 注销 → 事件 join）已具备；缺口在运行期可替换依赖：SetWorkerEndpoint、SetPermanentFailureCallback、PluginService/TaskService 四个 callback setter、TaskService 构造内自注册 SetRemovedCallback。
- C03 设计：回调全部改为构造期固定（PluginServiceOptions/MasterSessionOptions 增加字段；TaskService 新增 TaskServiceCallbacks 聚合，避免改动不在白名单的 TaskTypes.h）；WorkerApp 在 RPC Server 启动并解析真实 endpoint 后再构造 MasterSession，回调经原子指针 m_sessionTarget 转发；TaskService::OnPluginRemoved 提升为公共方法由 WorkerApp/StandaloneApp 接线。
- C03 停机顺序约束：pluginService.Stop()（join 健康线程）必须先于 m_taskService.reset()，否则健康线程回调与 unique_ptr 重置竞争；~WorkerApp 前 m_sessionTarget 置空保证成员逆序析构安全。
- Master 侧旧 instance/revision 拒绝属既有行为，C03 白名单不含 Master 文件，由既有 Master 测试覆盖。
- C03 实施确认：TaskServiceOptions 位于 TaskTypes.h（不在 C03 白名单），故 TaskService 回调采用 TaskService.h 内的 TaskServiceCallbacks 聚合注入，未触碰 TaskTypes.h。
- WorkerApp 在 StartImpl 解析真实 endpoint 后才构造 MasterSession；业务回调经 std::atomic<MasterSession*> m_sessionTarget 转发，Stop/析构时置空，避免会话构造前通知竞态与析构悬空。
- C03 审查确认：RunEventLoop 停机分支遇一次 RPC 失败即丢弃事件（无重试、不区分临时 UNAVAILABLE），违反 flush 有限重试合同；TryMakeRoomNoLock 队列全为终态时拒绝新终态，容量 1024 以上未终态任务停机时会静默丢终态；FakeMaster 无法注入临时失败，关键失败路径未被验证。
- C03 补充整改：RunEventLoop 停机分支现在将 UNAVAILABLE 归类为临时失败并在刷新预算内有限重试（队首重排保持 FIFO，等待间隔不超出剩余预算）；其余业务码与重试耗尽构成确定失败条件，丢弃并 WARN 后才继续/注销。TryMakeRoomNoLock 在队列全为终态时允许终态事件突破容量（以 Job 数为天然上界），终态不再被静默拒绝；非终态丢弃仍计数。MasterSession.cpp 补充 <exception> 直接包含。
- C03 审查遗留：WorkerApp 回调经 atomic<MasterSession*> 转发依赖停机顺序，属已记录的维护风险，本轮不改结构。
- C03 第二轮审查：无界终态队列违反有界合同。正确不变式——事件按 Job 合并，待定终态事件数 ≤ TaskService 绑定数上界（maxTasks + maxTerminalTasks），WorkerApp 须将 eventQueueCapacity 归一化为 ≥ 该值；队列全为终态时新终态硬拒绝并计数（仅配置错误可达）。选用"硬上限+容量不变式"，不采纳背压/outbox（超出本阶段范围）。
- C03 第三轮审查深挖：maxTasks+maxTerminalTasks 不变式不成立——C02 终态清理保留 binding 最小状态但不删除，Master 阻塞期间历史终态可任意积压；任何固定容量都无法保证停机终态准入。
- 最终设计：单队列硬上限 eventQueueCapacity + 停机终态保留区 terminalEventReserve（WorkerApp 归一化为 maxTasks）；运行期事件（含终态）准入上限为 capacity-reserve，保留区仅在 PrepareStop 后对终态开放；PrepareStop/Stop 两阶段停机使 TaskService.Stop 的 ≤maxTasks 个终态必然可入队；事件线程在 producersDone 前不在空队列退出。Publish 返回 PublishAdmission（Accepted/Coalesced/Rejected），WorkerApp 对 Rejected 记 WARN，杜绝静默丢弃。
- 不变式论证：PrepareStop 时 RPC 入口已停，保留区槽位 = reserve ≥ maxTasks ≥ 活动绑定数；PrepareStop 到 producersDone 之间能产生终态的 Job 仅为既有非终态绑定（Stop/驱逐/查询失败共享同一绑定池），故保留区不会耗尽。
- C03 第四轮审查确认三缺陷：flush 预算在 PrepareStop 起算，快照 join/TaskService.Stop 可耗尽预算致停机终态入队无人发送；在途事件出队后不计容量，停机重试重入可突破硬上限且同 Job 新修订已入队时 push_front 产生重复 order 节点；六布尔状态机存在非法窗口且 PrepareStop 并发不安全。
- 收口设计：SessionPhase 五态（Created/Running/PreparingStop/Draining/Stopped）；deadline 仅在 kDraining 设置，事件线程仅在 kDraining 按 deadline 退出；PendingEvent.inFlight 使在途事件始终计入容量与合并模型（成功遇新修订清 inFlight 重发，失败清 inFlight 原队首重试，无需重新准入）；驱逐跳过 inFlight；PrepareStop/Stop owner-waiter（快照 join 与停机完成经 phaseCondition 等待）。
- C04 调研关键结论：dcp::master 类型零生产引用（WorkerTypesTest 为假测试）；WorkerService/WorkerTaskClient/JobService 存在 Proto 泄漏，JobRegistry 已 proto-free；Start 响应丢失现被错误 FAILED（JobService.cpp:90-99），GetJob UNAVAILABLE 批量失败（:146-151）；LocalWorkerExecution 是唯一子类，C04 改用 JobExecutionSink 构造期固定注入；对账收敛支点是 C02 的 Worker single-flight。
- 治理机制确认：C04 白名单遗漏 src/master/CMakeLists.txt:33（列有 WorkerSessionTypes.h），以基线勘误在 C04 Start HEAD 前补入；新增文档须同步 C04～C09 目录快照，否则 Tree 门禁失败。
- C04 实现审查未通过：jobId 占位忽略插入结果会误删既有对账项；accepting 初值和 Stop 锁边界允许半启动/停机穿透；无效快照被无条件收敛；Master/Standalone 先开放 Server 后启动 JobService；Worker 调用结果映射错误地让 failure_reason 覆盖结构化 OperationCode。
- C04 补充整改边界：优先修复生产业务不变量；只增加能证明碰撞、停机、无效刷新、状态映射和响应丢失对账的最小测试；同时补齐四个既有越界适配文件的阶段白名单及验收记录。
- C04 最终复核确认 Proto3 未知 `JobState` 不能依赖 `UNSPECIFIED` 检查；传输适配层必须同时使用 `JobState_IsValid` 校验，否则默认映射为 Pending 会错误收敛对账项。

- C05 调研确认：RuntimeDb 原实现 Initialize 直接写 ready=1，连接无并发串行化，QueryWorkers/QueryPlugins 扩大为第二套业务读取 API，且 WorkerService 完全未调用投影写接口。
- C05 投影边界固定：WorkerService 内存状态先提交，随后在状态锁外尽力写 SQLite；注册投影为 OFFLINE，首个有效快照单事务切换 ONLINE 并完整替换 Plugin，注销、替换和过期投影为 OFFLINE/UNKNOWN；任何写失败只禁用投影。
- C05 生命周期固定：Initialize 重建数据库并写 owner_pid/mode/ready=0；Master/Standalone 全部核心服务启动成功后 SetReady(true)，开始 Stop 或启动失败回滚时先 SetReady(false) 再关闭。
- C05 API 收口：删除 RuntimeDb 的 C++ QueryWorkers/QueryPlugins；测试和 dcpctl 通过独立只读 SQLite 连接查询。RuntimeDb 单连接由 bthread::Mutex 串行化。
- C05 路径基线：Master 与 Standalone 默认值统一引用相对安装前缀的 `data/plugin_runtime.db`；Standalone 使用 `standalone.runtime_db.path`，避免普通用户无法写 `/run/dcp`。
- C05 并发顺序补强：WorkerService 在内存锁内分配全局单调 projection_sequence，SQLite 事务在锁外执行时以序列条件拒绝迟到写；Plugin 行同样携带序列，避免插件跨 Worker 迁移时被旧快照搬回。

## C06 关键发现

- Worker 的 MasterSession::Start 会同步执行 RegisterWorker RPC，因此“先完整启动 WorkerApp，再启动 MasterApp”在现有正式接口下不可成立；Standalone 必须先让 Master 控制面监听，再启动 Worker 注册，整体 ready 仍以两者全部成功为准。
- Standalone 本地 Task Adapter 是第三套执行语义，会绕过 WorkerTaskClient 的序列化、Ready Gate、instance fencing 和传输错误处理；删除旁路后，单机与分布式共享同一任务链。
- 固定 endpoint 是进程身份合同，不是 Server 启动后的派生结果；Worker、ModelHost、PluginHost 与 Standalone 的生产配置均在监听前拒绝端口 0，注册只使用预先确定的 advertise endpoint。
- Plugin 注册目标存在时，advertise endpoint 必须显式可反连；listen 与 advertise 可以相同，但不能依赖 brpc 启动后读取实际地址。
- App 是 Resolver、Executor、Runtime、Server 和 RegistrationSession 的唯一生命周期 owner；Main 仅保留参数/配置覆盖、日志、信号和 Start/Run/Stop。
- Plugin YAML 先提供进程默认值，实例 CLI/位置参数再覆盖 package、listen、advertise、worker 和 plugin.db；跨字段完整性必须在合并后由 App 再校验。
- Standalone 公共头文件只前置声明 MasterApp/WorkerApp，避免把 Master/Worker 私有头和大规模依赖泄漏给所有 Standalone 使用者。
- V2 为回避构建依赖把 `PluginProcessConfig` 做成伪 header-only，并手写第二套 YAML 标量解析器；这会放大编译依赖、暴露实现细节并制造配置语义漂移。V3 恢复 `.h/.cpp` 分离，统一使用 `YamlReader`，实现编入两类 Host 已共同依赖的 `dcp_plugin_runtime`。
- C06 原白名单遗漏了实现共享配置、延迟 ready 和租约安全周期所必需的 CMake/Master/RegistrationSession 文件；应修正阶段治理范围，而不是用头文件塞实现或复制代码绕过门禁。
- Plugin 配置的 `lease_ttl` 不是 Worker 租约真相来源，只能作为 Worker 未返回有效 TTL 时的兜底；一旦注册成功，续租周期必须依据 Worker 返回的实际 TTL，配置 `renew_interval` 只能缩短而不能延后安全周期。
- ModelHostApp/PluginHostApp 的 bool Start 合同不仅要收敛显式返回失败，也必须捕获 Resolver、Executor、Runtime、Server 和注册会话构造中的异常并执行同一逆序回滚。
- WorkerApp 已有启动状态机也必须吞并 StartImpl 异常并执行同一回滚；否则异常会把状态永久留在 Starting，Standalone 回滚调用 Stop 时将等待无人完成的状态转换。
- Master 在分布式模式可以于自身核心服务完成后发布 ready；Standalone 必须延迟到内嵌 Worker 完成正式注册。为此 MasterApp 提供受控 ready 更新，但 RuntimeDb 写失败仍按 C05 投影降级语义不阻断业务。
- Standalone 的 RunUntilAskedToQuit 不能持有或反复解引用可能被 Stop 移走的组合对象；等待循环只观察原子运行状态与 brpc 退出信号，生命周期对象统一在互斥区内转移所有权。
- listen endpoint 可以绑定通配主机，但 advertise、Worker endpoint 和 Master 控制地址属于跨进程连接身份，必须拒绝 `0.0.0.0`、`::`、`*` 等不可反连地址。
- 固定 endpoint 合同必须同步到开发启动脚本：旧脚本把插件注册目标误取为 `standalone.port=8710`，并把监听用的 `0.0.0.0` 同时当作注册地址；正确做法是由 C++ 读取共享 `plugin.worker_endpoint`，脚本只显式提供每个实例的固定监听和可反连 advertise 地址。
- Standalone 的 HTTP、Master 控制面和 Worker RPC 是三个独立监听端口；配置阶段必须拒绝 Worker 端口与前两者冲突，不能把失败推迟到半启动状态。
- C06 首轮本地验证暴露的是测试合同漂移而非生产 ready 失败：两个 Standalone 测试仍查询已废弃的 `runtime_meta(key,value)`，真实 C05 Schema 为单例行的 `ready` 列；E2E 捕获 SQL 错误后固定轮询 5 秒，造成失败与耗时增加。测试必须直接查询 `SELECT ready FROM runtime_meta WHERE singleton=1`。

## C07 关键发现

- C05 已验收的 RuntimeDb 是单向运维投影，不是待删除的第二权威库；旧设计中“删除 plugin_runtime.db”的结论已被后续阶段合同取代。
- Schema v4 的价值是删除静态身份冗余，不是建立通用插件目录模型；单表五字段足以支撑 `PluginIdentityResolver`，`model_info` 属包内元数据。
- 迁移安全的最小充分实现是明确版本图 + 同目录一致性副本 + 完整校验 + 原子替换；引入通用 Migration Framework 或整安装目录事务没有现实收益。
- `plugin_id` 是外部兼容合同，迁移工具必须比较迁移前后完整 identity 集合，不能只看记录数和 `user_version`。
- `dcpctl` 的 RUNNING 必须同时满足进程身份与运行投影；活 PID 但 ready 未发布、Worker 未 ONLINE、Plugin PID/endpoint 不匹配都应显示 UNKNOWN。
- C05 允许 dcpctl 通过独立只读 SQLite 连接消费 RuntimeDb；C07 一次加载快照后聚合，避免逐 Plugin 重复打开数据库。
- Shell 不应读取 Plugin 的 `package_dir/listen/advertise/worker/db` 等进程字段；它只定位实例 YAML 并传 `--config`，完整解析、校验、包加载、ABI 和 `plugin_id` 均由 C++ 负责。
- Model 与 Host 允许同名，因此 PID 文件、systemd unit 和命令目标必须携带类型，不能继续用 `<name>.pid` 或 model-first 猜测。
- systemd unit 调用 `dcpctl --foreground` 时必须绕过 process-manager 路由，否则会递归调用 `systemctl start` 自己。
- Worker 可以连接远端 Master；systemd 只能用 `After=dcp-master.service` 提供本机共同启用时的顺序，不能用 `Wants/Requires` 强制拉起本地 Master。
- `kill -0` 对 zombie 仍成功；精确 PID 状态需要同时读取 `/proc/<pid>/stat`，否则停止耗时和状态都会漂移。
- 升级预检必须发生在覆盖二进制之前；用户配置是现场资产，即使 `--force` 也不应静默覆盖，发布版本应写为 `.new`。
- C07 初始白名单漏掉四个直接创建 v3 数据库的 App/CLI 测试。Schema 合同变化必须传播到所有直接建库 seam，最小治理勘误优于制造兼容 v3 的生产旁路。
- Schema v4 删除 `model_info` 后，ModelHost `--verify` 不能继续做六字段数据库对比；正确边界是 Executor 校验包，Resolver 校验静态身份，仅对 package_version 提供数据库差异诊断。
- Host verify 不能退化为 Shell 检查文件存在；PluginHost 需提供不监听、不注册的 Executor 短路径，使 dcpctl 只做命令路由。
- CMake 中 `dcp_plugin_host` 输出到 `build/<mode>/plugin_host/`，部署脚本必须引用目标真实输出，不能凭 ModelHost 的 `bin/` 路径类推。
- stop 是故障恢复命令，显式给出 Plugin 类型时不应依赖实例配置仍然存在；start/restart/verify 才要求完整配置。
- systemd 的 `StartLimit*` 属于 `[Unit]`，核心与 Plugin unit 必须采用同一位置和重启语义。

- Plugin/Worker 状态不能只核对各自行投影；还必须确认 RuntimeDb 的 owner PID 存活、exe 与 mode 匹配且 ready=1，否则旧进程留下的投影会误报 RUNNING。
- Standalone 与 Master/Worker 是互斥部署模式，systemd 应通过 `Conflicts` 在启动前拒绝并行，而不是等待端口绑定失败。
- 发布包中的新装 `plugin.db` 也必须在复制文件前执行 v4 只读校验，不能只相信打包阶段已经生成成功。

## C07 V2 修正发现

- `set -u` 下同一条 `local` 声明不能引用刚声明的变量；状态采集必须分步初始化 `service/expected/endpoint`。
- 测试假二进制中的 C 字符串应写 `\n` 转义而不是 `\\n`；后者记录的是字面量反斜杠和 n，会伪造启动参数污染。
- `--require-current` 的第一判据必须是 `PRAGMA user_version`；版本不匹配时不应先用 v4 表结构错误掩盖版本合同。
- 遗留术语扫描应覆盖生产运行时与配置，不应扫描构建器和测试夹具中的合法局部变量。
- 卸载不能无参数调用 `stop.sh` 后忽略失败；必须枚举 typed Plugin PID、按 Worker→Master→Standalone 顺序精确停服，失败即中止删除。


## C08 完整源码复审与实施发现

- C07 完成后的主架构方向成立，但原 C08 白名单只允许文档和测试入口，无法修复租约失效、PluginRuntime 无界、生命周期竞态等生产问题；C08 必须扩展为 01～04 四个切片。
- PluginDirectory 不应在 Select/Capture 中静默删除过期实例；过期必须显式返回 `PluginRemoved{kLeaseExpired}`，由 PluginService 在锁外完成 Channel、Task 和算法投影副作用。
- PluginClient 的 Channel key 是完整 endpoint，删除接口必须精确 `erase(endpoint)`，不能以 instanceId 命名或做子串匹配。
- PluginRuntime 的容量权威值是 `active + waiting_sync + accepted_async`；同步和异步共享 `maxRunning + maxQueued`，终态记录按保留时间、数量和结果总字节有界。
- TaskService 的清理对象是结果正文，不是幂等绑定；改名为 `resultRetention/maxRetainedResults` 并用重复 Start 回归锁定该语义。
- MasterApp、ModelHostApp、PluginHostApp 与 RegistrationSession 采用各自内部最小状态机即可，不需要创建通用 LifecycleManager。
- 固定进程 endpoint 解析适合进入 `common/Net/Endpoint`；PluginRegistrationRpc 的 DNS/CIDR 安全策略属于注册边界，不与配置解析强行合并。
- `CMAKE_SYSTEM_PROCESSOR` 才是交叉编译目标架构权威；告警应由 `dcp::warnings` target 传播，只有生成 Proto 源可以局部 `-Wno-error`。
- CTest 的 module/layer 标签是测试集合权威；所有测试包括 Bellhop 和 CLI 均显式标记，`run_tests.sh` 不再保存目标名清单，XML 在同一次 CTest 中产生。
- ModelHostMain 只负责模式分发和诊断展示；Schema v4 查询与同名版本枚举归 `PluginIdentityResolver`。
- C08 完整补丁直接基于 `151a2bfdd3ba291229b3d4c4548f5d81a4fee6d5`，正式阶段 Start HEAD 仍为 `99092ab3748507b1e0584af46e11ecf557ece484`。


## 2026-08-05 C08 阶段验收

- C08 生产整改提交固定为 `159017ce28f6b1ecf78836b9bb32015c68a96c97`。
- Debug 与 Release 构建均通过。
- Debug 与 Release 全量测试均为 `51/51 PASS`；Debug 额外重复执行一轮仍为 `51/51 PASS`，未发现随机失败。
- 新增 Endpoint 与动态测试集合测试均进入全量 CTest；51 个测试全部具有明确的 module/layer 标签。
- C08 Scope 为 `79/79 PASS`，累计 Tree 为 `457/457 PASS`。
- 目标依赖方向检查和 `git diff --check` 均通过。
- 插件租约失效闭环、Channel 精确删除、PluginRuntime 有界性、生命周期竞态、Endpoint、构建告警、测试集合、Resolver 边界和活跃文档均已完成收口。
- C08 满足阶段验收条件，状态更新为 `ACCEPTED`；C09 保持 `TODO`，由后续独立提交启动。
