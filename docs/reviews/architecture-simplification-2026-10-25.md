# 当前实现与架构简化审查及整改（2026-10-25）

> 历史说明：本文涉及的进程/单任务内存预算、估算及原资源控制模块已退役，现由并发与业务容量限制替代；相关旧结果不作为当前实现的验收证据。

第 1–8 节保留审查时的问题证据与验证边界；用户授权后的实施、测量与验收见第 9 节。原审查行号不代表整改后的代码位置。

## 1. 结论与范围

当前主架构适合继续保留：统一 PlatformApp 装配三角色，Job 单向调用 Task，插件独立进程执行，业务结果、实际执行退出和通信尾部分别确认。没有足够证据支持全仓重新分层、合并这些生命周期，或增加通用 Manager/Adapter。

下一轮宜先修正两处局部行为问题，补齐普通 HTTP 正文的发送责任，再删除无消费者状态和存储分支。本报告列出 **9 项可执行建议，另有 1 项先测量再决定的候选**。没有按文件长度、类数或复杂度指标要求机械拆分。

审查基准：

- 日期：2026-10-25，Asia/Shanghai；VERSION 为 1.6.1。
- Git HEAD：a88fe35de3e2fb009178b42fdf07faae890aa5c3。
- 开始时原生 WSL 工作区干净；审查期间出现其他并行工作的未提交修改，已重新核对受影响的 TaskCoordinator、Codec 和文档，未覆盖或回退这些修改。
- 下文行号基于收尾时工作区，不仅指 HEAD；工作区差异和文件摘要保存在 build/verification/architecture-simplification-review-2026-10-25/。
- 审查阶段只新增本报告和本地证据；后续整改另在第 9 节记录。没有提交、部署或发布。

| 范围 | 检查深度 |
|---|---|
| application、Job/Task/Node、execution | 装配、准入、父子绑定、失败传播和资源回收的关键路径 |
| plugins/framework | 执行准入、子调用、结果确认和真实退出跟踪 |
| api、transport、payload、storage | HTTP 两种正文路径、协议转换、载荷归属、临时/持久存储消费者 |
| projection、config、contracts、CMake | 当前合同、局部实现、目标依赖及实际头依赖 |
| Model/声学接入、部署脚本 | 边界和入口抽查，未逐行审查全部实现 |
| 外部数值核、全量运维脚本、跨机运行 | 不在本轮深入审查和运行验证范围 |

“静态确认”“条件性风险”“无消费者证明”和“待测量建议”分别标明。现有测试通过不证明新边界场景已覆盖，也不代表拟议整改已完成。

## 2. 建议总表

P2 表示值得安排的行为、容量或维护问题；P3 表示低风险清理、文档维护。优先级不代表需要一次完成全部项目。

| 编号 | 优先级 | 建议 | 证据性质 | 主要收益 |
|---|---|---|---|---|
| R01 | P2 | 子任务正常拒绝直接返回业务结果 | 静态确认错误分类丢失 | 删除异常往返，恢复容量/深度语义 |
| R02 | P2 | 结果确认按到期顺序或公平轮转调度 | 可构造的调度饥饿风险 | 慢失败记录不再长期阻塞后续确认 |
| R03 | P2 | 普通 HTTP 正文复用发送尾部所有权 | 静态保障差异，压力影响待复现 | 统一许可释放位置，限制慢客户端积压 |
| R04 | P2 | 删除 ChildCallState 无消费者统计 | 仓库内读写/调用核对 | 减少影子状态、锁和异常恢复样板 |
| R05 | P2 | 退役 FileStore 无消费者持久留存 | 仓库内调用核对；外部合同须确认 | 缩小临时存储状态和依赖 |
| R06 | P2 | 仅为控制能力建立 FileStore | 装配与所有权核对 | 移除纯 execution 的无用磁盘依赖 |
| R07 | P2 | 宽树避免逐项精确 reserve | 复杂度推导，未测吞吐 | 减少协调器锁内分配和搬移 |
| R08 | P3 | 删除清扫结果 releaseTokens 镜像 | 只有测试消费 | 收窄接口，减少字符串复制 |
| R09 | P3 | 清理现行文档中的旧合同 | 文档与当前代码直接冲突 | 降低使用和维护时的判断成本 |

## 3. 行为与资源责任问题

### R01：子任务正常拒绝经过异常转换，丢失错误分类

**证据。** [TaskCoordinator.cpp](../../src/platform/task/TaskCoordinator.cpp) 的 AdmissionFailure（36–37 行）把树容量、深度失败映射为 kUnavailable；PrepareChildTaskRecord（1063–1065 行）却只取该结果的 message 抛出 invalid_argument，外层 catch（1083–1086 行）统一返回 kInvalidArgument。985–986 行准备名额不足抛出的 runtime_error 也经过相同改写。

[TaskTree.cpp](../../src/platform/task/TaskTree.cpp) 208–218 行区分 kDepth/kCapacity。默认根深度为 0，允许深度 1～8；深度 8 的父任务继续派生深度 9 的孩子时拒绝。每树 1024 条记录包括根，尝试第 1025 条时拒绝。这些正常容量拒绝最终会成为参数错误。TaskPublication、TaskControlRpc、ExecutionCodec 原样传播错误码，没有后续恢复分类。

**最小改法。** 正常拒绝直接返回已有 AdmissionFailure，准备名额不足直接返回容量结果；真正异常仍在边界隔离。不需要新错误体系或新的接口层。

**保留条件。** 不能只把 throw 改成 return：1051 行已经插入 taskRoots，必须先撤销索引，或用局部 scope guard 管理未提交索引。保留后续绑定失败的 DiscardUnboundTask、计数回滚、准备信用 scope guard，以及 Call 的目录预留。并行工作已把 Preparation 类型改为 scope guard，但未解决错误分类。

**验收。** 补协调器消费者回归，覆盖深度、每树容量和并发准备容量，断言 kUnavailable、NotStarted、索引及预留无泄漏。现有 TaskTreeTest 只证明值层返回对应枚举，不能代替上层转换验证。

### R02：结果确认循环按 taskId 优先，慢失败组合可饿死后续任务

**证据。** [PluginTaskDelivery.cpp](../../src/plugins/framework/delivery/PluginTaskDelivery.cpp) 245–255 行按 std::map 的 taskId 顺序选第一个已到期记录并 break。180、190 行同步执行确认/查询 RPC；失败后 231 行设置 retryAt。默认退避 100 ms、RPC 超时 3000 ms，见 [PluginTaskDelivery.h](../../src/plugins/framework/delivery/PluginTaskDelivery.h) 29–30 行。

**触发推导。** 排序后的 A、B、C 同时待确认，A/B 每次慢失败都超过退避时间。处理完 B 时 A 又到期，处理完 A 时 B 又到期，选择可一直为 A→B→A→B。C 即使可以立即确认也可能一直得不到处理，持续占用有限接纳槽。这是静态条件推导，未声称已运行复现。

**最小改法。** 在现有扫描中选择最早 retryAt，或采用公平轮转位置；无需增加线程、通信层或通用调度框架。

**保留条件。** 准确实例绑定、原始/备用报告策略、只重确认元数据、实际关闭后回收槽位和宿主停止期限全部保留。不能通过丢弃未确认记录来消除积压。

**验收。** 增加三个并存记录的确定性测试：前两项持续慢失败、第三项可确认，后者须在有界轮次内处理。用调用顺序断言公平性，保留现有丢失确认、容量和停止回归。

### R03：普通 HTTP 目录正文未复用完整结果的发送尾部保障

**证据。** [HttpServer.cpp](../../src/platform/api/HttpServer.cpp) 660–662 行在 response.result 为空时调用 WriteResponse 后返回。70–78 行把普通 response.body 复制进 brpc IOBuf，没有把 Admission 或内存租约交给 IOBuf；只有 WriteResult（448–452、480–491 行）保留 Payload、原预算及入口许可到最后引用释放。

接收 Reader 在正文完成后销毁，取消通知和接收登记使用弱引用，未发现普通响应另有覆盖发送尾部的 Admission 强引用。[HttpGateway.cpp](../../src/platform/api/HttpGateway.cpp) 305–358 行的完整插件目录使用普通 JSON 正文，随发布和操作数量增长。

**影响。** 慢客户端仍占有发送队列时，普通目录请求已归还入口许可，后续 GET 可继续构造并排队响应。这里不是 UAF，IOBuf 已复制正文；也不能据此宣称已发生 OOM。现有合同和测试重点保障完整计算结果，未完整覆盖普通大 JSON。

**最小改法。** 非空普通正文复用现有拥有型发送尾部逻辑，统一许可释放位置。目录 JSON 构造和序列化另须明确预算或输出边界；仅给已构造的字符串加租约，不能证明 JSON 树与 dump 的峰值已计费。

**保留条件。** 完整结果零复制、原 MemoryLease 直接交付、错误 JSON、Content-Length、零正文及探针语义不变，不恢复第二份完整结果发送预留。

**验收。** 复用 HttpServerTest 的慢客户端/小 socket 缓冲夹具，改用大 response.body、maxConcurrency=1：首响应未排空时第二个同组请求受限，断连后额度恢复。现有慢发送用例使用 ResultReply/response.result，不能替代这一测试；目录预算另测最大合法目录和额度不足。

## 4. 无效状态、分支与资源依赖

### R04：ChildCallState 留有无消费者的影子统计

**证据。** [ChildCallSession.cpp](../../src/plugins/framework/execution/ChildCallSession.cpp) 422–530 行维护私有 Snapshot：

- stopping 只有 false 初值，452 行读取，无写入；
- inputSize 只有 460/519 行增减；
- waiting 只有 694/794 行增减；
- resumeQueued 只有 600/608/614 行增减。

没有快照读取接口或其他业务消费者。真正输入准入由 RuntimeAdmission 维护；ExecutionRuntime 从运行记录计算等待与恢复快照。EnterActivity(bool resume)（593–619 行）的唯一调用恒传 true，参数及 catch 回扣只服务这些统计。

**最小改法。** 删除 Snapshot、统计增减、恒真参数和统计专用同步，仅删除 InputReservation 析构中的统计回扣；直接缩短现有方法即可。

**保留条件。** owner 弱引用仍供 Extend/Take 获取资源，不能顺带删除；去锁前核对每份 InputReservation 的串行使用合同。保留 RuntimeAdmissionLease、MemoryLease、RuntimeDrain::Lease、ExecutionExitLease 和析构顺序，尤其零字节子调用尾部。

**验收。** 复用 ChildCallsTest 的共享输入、父超时后捕获保活、停止查询异常、恢复排队取消和捕获析构用例，核对 ExecutionRuntime/UnifiedExecution 的恢复及停止行为。不要为删除的统计再建替代账本。

### R05：FileStore 持久结果与下载登记能力没有仓库内生产消费者

**证据。** [FileStore.h](../../src/infra/storage/FileStore.h) 20–24 行仍公开持久模式；[FileStore.cpp](../../src/infra/storage/FileStore.cpp) 393–543 行保留 SQLite 索引恢复/提交，后部继续维护 Retain、Retention、SweepExpired。全仓 src 调用核对中，持久模式只在本类实现被检查；留存及按 objectId 下载等接口的外部消费只在 FileStoreTest。

[Payload.cpp](../../src/infra/payload/Payload.cpp) 的正式路径使用预留、增量写入、提交和 TakeFile。最终 HTTP 结果直接内存交付，已经退出留存路径。遗留功能仍带来到期/待删除状态、索引一致性和 dcp_storage 对 SQLite 的依赖，见 [infra/CMakeLists.txt](../../src/infra/CMakeLists.txt) 48 行。

**最小改法。** 确认没有承诺支持的仓库外消费者后，删除无消费者持久模式、相应专属下载登记接口和测试，使 FileStore 聚焦临时载荷事务。仓库内无调用不等于可以任意破坏外部 ABI；确有外部消费者时先列明合同。无需为潜在未来用途另建策略接口或 Manager。

**保留条件。** 事务身份/token 防旧回调、FileWriter 回滚、完整提交、FileLease/目录锁、物理删除后退额及代次隔离继续保留。不得清理用户历史结果文件或迁移历史库；对含 results.sqlite3 目录的拒绝保护仍有价值。静态身份和运行投影仍用 SQLite，本项不删除全项目 SQLite。

**验收。** 先列出生产消费者，再验证临时存储、Payload、TaskStream、子结果及停止尾部，重跑依赖检查。删除持久专属测试不能算业务验证通过。

### R06：纯 execution 仍创建无正文消费者的 FileStore

**证据。** [PlatformGeneration.cpp](../../src/platform/application/PlatformGeneration.cpp) 119–147 行在区分角色前创建 FileStore；execution 分支只向 ExecutionRuntime 传 options/instanceId。ExecutionRuntime 没有该 store 成员或消费者，NodeExecutionRpc/PluginInvocationRpc 通过 TaskRelay 中转正文。只有 ControlRuntime 将 files 注入 Job 输入、TaskPublication 和 HTTP 统计。

FileStore 构造创建目录、owner 文件、flock 并清理失活代次（364–390 行），使纯执行角色依赖原本不用的缓存目录可写。PlatformConfig.cpp 52–56 行也无条件校验该目录和存储容量。

**最小改法。** 仅在 control/combined 的现有装配分支创建 FileStore，并按角色收窄缓存专用配置校验；无需新工厂。execution 使用的 maxInputSize、MemoryBudget、流背压不能删除。

**行为边界。** 当前无条件构造还会清理旧代缓存：若 control/combined 崩溃后切为 execution，角色化创建会把这次回收推迟到下次启动控制能力。须明确纯 execution 是否承担此维护责任；若要继续承担，应显式保留清理行为，不能宣称完全无行为变化。三角色都有 RuntimeDb/NodeProjection 消费者，不能一并移除。

**验收。** execution 配置独立可写投影路径、不可用的载荷缓存路径时，仍能启动、登记和中转；保留 control/combined 的存储构造失败和回滚用例。另核对角色切换时旧代文件、活跃 owner、未知文件的清理规则。

## 5. 局部实现与文档简化

### R07：宽任务树每追加一个孩子就精确 reserve

**证据。** [TaskTree.cpp](../../src/platform/task/TaskTree.cpp) 237 行每次执行 m_children.reserve(m_children.size()+1)，调用处位于协调器锁内。常见 STL 实现按显式 reserve 请求分配，取消几何增长；1023 个孩子可累计搬移约 52 万个迭代器。这是复杂度推导，尚未量测吞吐收益。

**最小改法。** 仅容量不足时几何扩容，受已有 maxTasks 约束。保留“可抛分配在前、关系和索引提交在后”的强异常保证；不能直接删 reserve，把可能抛出的 push_back 留在提交末尾。

**验收。** 稳定节点地址、叶节点回滚、子树取消、容量上限保持；增加宽树和分配次数诊断，不用脆弱的耗时阈值做单测。不需要新容器或索引。

### R08：Job 清扫结果可删除 releaseTokens 平行镜像

**证据。** [JobTable.h](../../src/platform/job/JobTable.h) 30–36 行同时返回 releaseResults/releaseTokens；[JobTable.cpp](../../src/platform/job/JobTable.cpp) 181–197 行为后者预留并复制 jobId/token。生产 [JobRegistry.cpp](../../src/platform/job/JobRegistry.cpp) 301–310 行只在同一锁内消费 releaseResults；JobService 使用超时 ID。releaseTokens 仅测试读取。

**最小改法。** 删除无消费字段、构建逻辑和机械断言，保留清扫结果的实际用途；无需替代类型或 getter。

**保留条件与验收。** JobRecord.resultToken、MatchesJob 以及接收/完成/取消/读取中的代次核验不变。复用清扫、未领取正文释放和旧代不能操作新代回归，不扩大为删除所有业务代次。

### R09：现行文档仍混入退役合同

| 位置 | 残留说法 | 当前证据 |
|---|---|---|
| [README.md](../../README.md) 99 行 | 未知和已移除键全部拒绝 | architecture.md 224 行及配置代码仅读取支持字段；PlatformConfigTest 有忽略旧路径/未消费字段用例 |
| [platform/README.md](../../src/platform/README.md) 开头和投影段 | 固定 result 目录、结果存储、运维格式 12 | JobRegistry 直接交接内存结果；RuntimeDb 为格式 14，同一 README 后文也说明不写最终结果文件 |
| [transport/README.md](../../src/transport/README.md) 86 行 | 64 KiB 以下内存、以上文件 | PayloadReceiver::Begin 200–225 行按热驻留和 MemoryBudget 选择；payload/README 已说明阈值退役 |
| [architecture.md](../architecture.md) 701 行 | 旧 solver_threads 明确拒绝 | 同文 224/963 行说明未读取字段忽略、旧 solver_threads 不再读取 |

**最小改法。** 在现行段落直接替换或删除旧规则，模块 README 维护当前合同并链接详细来源；历史过程留在验证记录/归档。不要继续在文末追加“新规则覆盖旧规则”。

**验收。** 对照实现、模板、消费者核对语义和链接；纯文档修订不新增无意义测试。这里应修正文档，不为旧文字恢复退役实现或 YAML 白名单。

## 6. 先测量再决定：退出报告扫描全部历史

[ExecutionTracker.h](../../src/plugins/framework/execution/ExecutionTracker.h) 57 行默认容量 65536；[ExecutionTracker.cpp](../../src/plugins/framework/execution/ExecutionTracker.cpp) 80–86 行在满容量准入时才回收一个记录。RetryReports（201–215 行）每 100 ms 持 mutex 扫描所有历史，即使没有待确认报告；满缓存空闲时理论上每秒约 65 万次判断，与准入、取消和查询共锁。

这是测量点，尚不能认定生产瓶颈。先测满历史、少量待确认记录时的空闲 CPU 和准入尾延迟；收益明确后再让重试只关注待确认项、空闲事件等待。新增索引有一致性成本，不应默认采用；有界幂等历史、失败报告重试和不重执行合同须保留。

## 7. 后续顺序与应保留的设计

以下阶段均为建议，尚未实施。

| 阶段 | 范围和依赖 | 验收重点 |
|---|---|---|
| A | R01、R02 独立小改，先补边界回归 | 正确错误分类、公平确认、无预留泄漏、不重执行 |
| B | R03 先明确普通目录预算，再复用尾部所有权 | 慢客户端、断连、容量恢复、完整结果零复制 |
| C | R04/R08 可独立；R05 先核对外部消费者；R06 明确清理职责 | 删除无用状态和依赖，真实租约保持 |
| D | R07 保持强异常保证；R09 随对应实现同步 | 宽树关系、分配诊断、现行说明一致 |

不建议为了“简化”削弱的机制：

- 业务完成、算法退出、通信尾部和报告确认分别决定不同资源能否释放。
- RuntimeAdmission、RuntimeActivity、RuntimeDrain 分别约束会话/输入、计算活动和真实尾部。
- endpoint+UUID、准确绑定及跨信任边界校验仍必要；锁释放、阻塞或跨节点后的复核不能按重复代码删除。
- 运维投影不参与调度，静态身份和实时目录不合并为同一权威。
- PImpl、std::function 或长文件本身不构成缺陷，须按依赖隔离、回调寿命和完整行为判断。
- 本报告不建议 C++20、新运行时依赖、公共协议改版或外部数值算法调整。

## 8. 实际验证及边界

本轮执行：

    git status --short
    git rev-parse HEAD
    python3 scripts/ci/check-target-dependencies.py --build-dir build/release
    python3 scripts/run_tests.py release --suite contracts --suite infra --suite transport --list
    python3 scripts/run_tests.py release \
      --regex '^dcp_(contracts_.*|infra_(file_store|payload|memory_budget|yaml_reader)|platform_(task_tree|task_coordinator|job_values|job_registry|projection_runtime_db))_test$' \
      -- --parallel 1 --no-tests=error
    git diff --check

依赖检查通过，覆盖生产禁链、核心源码、实际头依赖、独立测试链接和动态库。列出的 18 个测试目标只用于确认选择，不计作运行通过。

官方测试入口完成增量构建后，所选 **12/12 个 unit CTest 目标通过、失败 0，总测试耗时 0.82 秒**：contracts 3、infra 4、platform 5。期间存在并行编辑，这些结果属于执行时工作区，不能无条件覆盖其他工作的后续改动。

未运行全套 CTest、全量业务构建、HTTP 普通正文慢发送新复现、三任务确认公平性新复现、Sanitizer、性能基准、真实跨机规模、ARM 或宿主部署。未复用历史通过结果，也未把现有测试通过当作拟议整改完成。

### 收尾记录

2026-10-25 收尾补验使用官方入口，精确选择 dcp_platform_task_coordinator_test 和 dcp_platform_projection_runtime_db_test，DCP_BUILD_JOBS=2、CTest 单并行：

    python3 scripts/run_tests.py release \
      --regex '^dcp_platform_(task_coordinator|projection_runtime_db)_test$' \
      -- --parallel 1 --no-tests=error

**2/2 通过，失败 0，0.63 秒，官方入口退出码 0。** 这两项是前述 12 项的受影响子集，不相加成 14 项独立测试，也不声称重跑全部 12 项。补验前后核对 448 个源码、测试、构建、脚本及相关入口文件 SHA-256，变化数为 0。

本地证据目录包含 sources-before/after.json、worktree-before/after.patch、status-before/after.txt、head.txt、时间记录、changed-during-tests.json、followup-tests.log 和 followup-result.json。首次补验虽然两项测试通过，shell 的 exit 参数传递为空导致封装命令失败；已改用 Python 直接捕获官方入口退出码，并以上述最终成功记录为准。

审查阶段最终检查本报告相对链接和工作区空白差异；该阶段未修改任何现有生产源码或测试。文件摘要仅说明补验期间所列文件稳定，不承诺其他并行工作之后不再修改工作区。



## 9. 用户授权整改（2026-10-25）

### 9.1 范围、依赖与兼容性

实施从 `57397825c79e0abfbb50d3a01b029121602a219a` 开始；此时审查期间的其他工作已提交，工作区仅本报告未跟踪。
目标是关闭 R01–R09，并先测量第 6 节候选再决定改动；不改变科学算法、公共 Proto/RPC 版本、HTTP v4 路径或数据库格式，不提交、部署或发布。

阶段 A 完成 Task/Job、插件调度和无消费者状态清理；阶段 B 核对生产消费者后收窄存储、按角色装配；
阶段 C 完成普通 HTTP 发送与目录容量边界，并同步 Node 查询消费者；阶段 D 统一验证并更新现行文档。
各阶段保留完整失败/竞争/物理释放路径；不以缩短文件为目标增加接口层、索引、线程或依赖。

外部可见差异：正常容量/深度不足按 unavailable 传播；大目录或当前预算不足返回 HTTP 503，保持完整响应、不截断展示。
目录最多 256 个容量 profile；按可用普通额度决定本次上限，每份预留 256 KiB、最多 64 MiB，最终正文限 16 MiB。
详情先过滤 plugin_id，计算选择不依赖目录展示上限。普通响应的预算和入口许可保留到实际 socket 发送尾部。
FileStore 为仓库内部临时事务，删除无人消费的持久/TTL/objectId 读取接口；仓库与相邻 Global 未发现外部生产调用，安装规则也不导出该 SDK。
历史 results.sqlite3 目录拒绝当作临时目录打开，代次清理跳过，未自动删除历史结果。纯 execution 不再创建/清理控制缓存；旧缓存留待下次 control/combined 启动清理。

### 9.2 已实施内容与行为验收

| 项目 | 改动与保留行为 | 对应验证 |
|---|---|---|
| R01 | 正常拒绝直接返回业务结果；scope guard 回滚尚未绑定的 childId，保留树/计数/会话信用回收 | 深度 9、1024 单树上限、16 路并发全局容量，断言 Unavailable、NotStarted、归还与排空 |
| R02 | 在原扫描中选择最早 retryAt；失败只后移自己的重试，不重放业务正文 | 三记录 A/B 慢失败、C 可确认；前三次确认顺序 A/B/C；旧 A 到期后新增 C，顺序 A/B/A；均不重执行 |
| R03 | 普通正文复用 Payload/IOBuf 所有权；目录先预留预算并限制聚合，完成后缩到实际容量 | 普通正文背压/断连/Stop/预算不足；256 与 257 档位完整成功/整体拒绝；过滤查询、小预算恢复 |
| R04 | 删除 ChildCallState 无消费统计、锁、冗余计数与恒真参数 | 保留已有子调用、运行门禁、真实退出与资源排空消费者 |
| R05 | 删除持久化/TTL/下载分支与 SQLite 链接；未 TakeFile 的已提交事务析构也回收 | 事务/token/低 FD/损坏读取/释放失败、真实租约、SIGKILL 两阶段、历史目录保护；ASan/UBSan/LSan |
| R06 | FileStore 只由 control/combined 装配；缓存专属配置只验证控制角色 | execution 在不可作为目录的既有缓存路径上仍可完成登记和真实调用；文件内容保持；控制失败回滚回归 |
| R07 | 满容量时按几何增长预分配，受树上限限制；提交仍在可抛分配之后 | 1024 节点宽树、撤销/再次接纳/绑定/取消，以及实际分配次数诊断 |
| R08 | 删除 releaseTokens 平行镜像，保留 resultToken 和真实结果释放 | Job 清扫/未领取结果/旧代隔离消费者 |
| R09 | 直接修正现行文档中的旧配置、目录、投影版本和驻留合同 | 对照实现/模板，文档链接与差异检查 |

上述行为已随第 9.4 节消费者验证完成；测试通过范围以实际命令为准。

### 9.3 测量驱动的优化与包络诊断

- TaskTree：实际实现副本只记录孩子 vector 的 capacity 变化。追加 1023 个孩子，基线 **1023 次分配、522753 次迭代器搬移**；整改 **11 次分配、1023 次搬移**。两版节点总数/子树大小均为 1024。未用耗时阈值替代行为测试。
- ExecutionTracker：65536 条已确认历史、两次各 3 秒空闲采样，CPU **159.7/162.0 ms → 0.657/0.668 ms**，约单核 **5.32%/5.40% → 0.0219%/0.0223%**；Find p99.9 **7548/5592 μs → 4.05/4.48 μs**。因此增加同锁待确认调度计数，无工作时事件等待；有待确认时仍用原扫描，不增加索引。三轮失败/后台重试/归零再唤醒回归覆盖历史回收。只证明本机满历史空闲负担改善，未测带大量未确认项的吞吐。
- 目录包络：合法极限身份/展示/操作名、64 个操作、控制字符触发六倍 JSON 转义；256 档位新增分配请求峰值 **38446011 B（36.67 MiB）**，低于 64 MiB 逻辑包络。最终正文 **14648371 B**，string capacity **17465344 B**，说明发送必须按 capacity+1 计费。1/64 档位峰值也低于对应包络。测量包含新增聚合/JSON/序列化分配，不含已有目录事实、分配器元数据或 RSS。

诊断及脚本保存在 `build/verification/architecture-simplification-implementation-2026-10-25/` 的 `domain/`、`plugin/`、`storage/`；它们是本地证据，不作为生产源码或新的运行依赖。

### 9.4 实际验证与剩余边界

最终生产实现与对应消费者均完成验证；没有遗留 R01–R09 实施项。第 6 节候选经测量后采用最小事件等待优化，未增加待确认 ID 索引。

实际命令（第一条由 root 运行独占委派工具，真正构建/测试以 ss 执行）：

```bash
python3 test/scripts/run_cgroup_tests.py --user ss -- \
  env DCP_BUILD_JOBS=4 python3 scripts/run_tests.py release \
  --suite contracts --suite infra --suite transport --suite platform \
  --suite plugin_framework --suite model --suite fast_acoustic \
  -- --parallel 2 --no-tests=error
DCP_BUILD_JOBS=4 python3 scripts/run_tests.py release \
  --regex '^dcp_platform_execution_outcome_flow_test$' \
  -- --parallel 1 --no-tests=error
cmake --build build/release --target dcp_platform dcp_fast_acoustic_plugin \
  dcp_model dcp_platform_node_route_index_benchmark --parallel 4
python3 scripts/ci/check-target-dependencies.py --build-dir build/release
```

- 最后一轮全消费者选择 **104 个 CTest，103 通过、1 失败，92.16 秒**，CTest 与 GTest 均无跳过。唯一失败 `dcp_platform_execution_outcome_flow_test` 的 execution 夹具使用默认投影目录，与并行目标争用已有 owner；日志明确为启动拒绝，尚未进入受测行为。保持生产代码不变，官方入口串行复验 **1/1 通过，1.79 秒**。因此 104 个目标分批完成，不宣称单次 104/104 全绿。
- 这轮包含正式 Model 进程、声学 HTTP、combined/control+execution、多节点及四种嵌套拓扑，不复用旧的环境跳过结果。运行前后核对 422 个 src/test/cmake/构建入口文件 SHA-256，无变化；之后只修正未注册 CTest 的性能探针临时 variant 引用并单独补编。
- 三个正式程序及 Node 路由性能探针最终构建通过；依赖守卫覆盖生产禁链、核心源码、实际头依赖、独立测试链接和动态库隔离。
- 独立 `build/architecture-simplification-storage-asan` 使用 GCC 15.2.0，`-fsanitize=address,undefined -fno-omit-frame-pointer`、`-O1 -DNDEBUG -g1`，精确构建 FileStore/Payload 两目标；启用 `ASAN_OPTIONS=detect_leaks=1:halt_on_error=1` 与 `UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1`，**2/2 通过，0.10 秒**。已核对两份生产源和两份测试源确实插桩，无新增抑制；完整配置/构建/CTest 命令见 `storage/asan-commands.json`。
- 14 个修改的自有生产 `.cpp` 使用 `clang-tidy-18 -p build/release --extra-arg=--gcc-install-dir=/usr/lib/gcc/x86_64-linux-gnu/15 --extra-arg=-Wno-unknown-warning-option --header-filter='^/home/ss/workspace/dcp/src/'` 全部退出 0；最后的 PluginTaskDelivery 修改另作复验。保留基线的命名、规模、冗余初始化等非阻断提示，不声称全仓零告警。
- 41 个修改的自有 C++ 文件通过 `clang-format-18 --dry-run --Werror`；本地文档链接与 `git diff --check` 通过。格式仅覆盖整改文件。

收口过程也记录失败证据：首次编译补齐新增 HTTP 回归的 JSON/测试客户端目标依赖；首次消费者执行发现 5 个旧合同断言（真实文件租约为 1、四种嵌套超深应为 503/unavailable），已迁移并通过最终消费者验证；Node 性能探针的 C++17 临时 variant 引用已改为局部拥有值并编译通过。失败或空选择没有当作通过。

证据目录包括 `consumers-final.log`（首次行为回归）、`consumers-verified.log` / `consumers-verified-details.log`（最终 104 项）、`consumers-verified-result.json`、`outcome-isolated.log`、`native-and-benchmark-final.log`、`dependencies.log`、`tidy-summary.json` / `tidy-delivery-final.log`、`format.log` 及三类独立诊断。源码摘要只证明对应运行期间未变化。

范围外记录：**P3 测试隔离**——ExecutionOutcomeFlowTest 的 worker 未设置独立投影 dbPath，可能与并行 CTest 争用默认路径；建议后续为各正式组件测试提供独占目录。本轮用串行复验消除验证阻塞，未扩大为测试框架重构。

未覆盖 TSan、完整 HTTP/插件链路 Sanitizer、跨机负载、ARM 实机、安装/部署/发布。局部 CPU/分配诊断不外推为生产吞吐或 RSS 硬上限保证。本节记录提交前验收，后续按用户指令提交；提交状态以 Git 历史为准。
