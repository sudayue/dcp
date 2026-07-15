# DCP 分布式计算插件框架完整整改计划

## 1. 规划目标

将当前“插件自注册 + Worker 转发 + Master 全局轮询”的实现整改为具备以下性质的生产级插件框架：

1. `plugin_id` / catalog `id` 路由语义在 Client、Master、Worker、Plugin 全链路无歧义、无字段丢失。
2. Master 只把作业发送给真实持有目标插件且租约有效的 Worker。
3. Master、Worker、Plugin 任一层重启后均能自动收敛，不依赖人工重启其他进程。
4. 旧实例、旧健康检查和延迟注销不能删除新实例，消除 ABA 竞态。
5. 实时可用性、持久化元数据和展示数据职责分离，不再出现 SQLite 与内存路由双真相。
6. 注册、反向验证、执行具备明确的身份校验、安全策略、并发限制和 ABI 契约。
7. 关键故障路径有自动化测试、指标、结构化日志和可执行运维文档。

## 2. 当前规划状态

- **当前工作：** R0～R8 整改实施完成，等待在专用 CI/真机执行动态检查与 aarch64 发布门禁。
- **规划产出状态：** complete
- **整改实施状态：** R0～R8 已完成
- **当前实施阶段：** 已完成——结构化观测、故障矩阵、兼容清理条件、文档与本机发布验证已交付。

## 3. 范围与非目标

### 3.1 纳入范围

- `src/common/Proto/` 中 Master↔Worker、Worker↔Plugin、Plugin→Worker 协议。
- Master Worker 拓扑、插件目录、元数据聚合和作业分发。
- Worker 插件注册表、注册服务、Channel 管理、健康探测和 SQLite 元数据。
- `dcp_model_manager`、`dcp_plugin_host` 的注册续租、ABI、并发和关停行为。
- Standalone 对相同 Worker 插件内核的复用。
- 单元、集成、系统、故障注入测试和架构文档。

### 3.2 暂不纳入

- 算法内部计算正确性和 Bellhop 物理模型重构。
- 本轮直接实现 gRPC 后端；只要求新领域模型不绑定 brpc，给未来 Adapter 留出真实 Seam。
- 自研通用容器编排系统；进程拉起、重启仍由 systemd/Kubernetes/部署脚本负责。
- 将 Master 改造成多副本一致性集群；本计划只保证单活动 Master 重启后的状态重建。

## 4. 总体设计决策

| 编号 | 决策 | 理由 |
|---|---|---|
| D1 | `plugin_id` 是唯一稳定模型身份；catalog `id` 是外部别名 | 避免两个并列主键在各层产生不同优先级 |
| D2 | 路由目标使用显式 presence/`oneof`，禁止用 proto3 默认值 0 表达“未提供” | 从类型层消除当前 `id=0` 缺陷 |
| D3 | 插件进程实例使用独立 `instance_id`，每次启动重新生成 | 区分稳定模型身份与短生命周期进程身份 |
| D4 | 注册返回 `lease_token`，续租、注销、驱逐都带实例代次 | 消除旧进程删除新进程的 ABA 竞态 |
| D5 | Worker 周期性向 Master 上报带 `revision` 的完整插件快照 | 支持重启重建、丢事件恢复和最终收敛 |
| D6 | Master 保存 `plugin_id → WorkerInstance[]`，显式选择 Worker 后使用直连 Channel | 全局 `rr` 无法保证插件亲和性 |
| D7 | SQLite 只存插件描述/展示元数据，不表示实时可用性 | 可用性必须由未过期租约决定 |
| D8 | ZIP 模型新 ABI 使用版本化纯 C 数据接口 | `std::string&` 和 C++ 虚表跨 `.so` 不是稳定 ABI |
| D9 | ZIP 模型默认串行执行，显式声明可重入后才开放并发 | 第三方算法线程安全不能由框架猜测 |
| D10 | 协议迁移采用“新增→双写/双读→切换→删除旧路径” | 降低跨进程滚动升级风险 |

## 5. 目标领域模型

```text
PluginDescriptor（稳定描述）
├── pluginId
├── pluginVersion
├── pluginType
├── algorithms[]
├── catalogId（可选别名）
├── metadataDigest
└── modelInfoJson

PluginInstance（短生命周期实例）
├── descriptor
├── instanceId（每次进程启动唯一）
├── advertisedEndpoint
├── generation（Worker 接受注册时生成）
├── leaseToken
├── leaseExpiresAt
└── healthState

WorkerSnapshot
├── workerEndpoint
├── workerInstanceId（每次 Worker 启动唯一）
├── revision（单实例单调递增）
├── generatedAt
└── pluginInstances[]
```

### 5.1 不变量

1. 一个请求必须且只能具有一个有效路由目标。
2. catalog `id` 必须先解析为 `plugin_id`，后续各层只按 `plugin_id` 路由。
3. Master 不得把任务发给未在目标插件索引中的 Worker。
4. 同一 `plugin_id` 可以有多个实例，但同一 Worker 上默认只允许一个活动实例；需要多实例时显式扩展为实例池。
5. 只有匹配当前 `instance_id + generation/lease_token` 的操作才能续租、注销或驱逐。
6. 过期租约不可用于执行，即使 SQLite 中仍存在元数据。
7. 相同 `revision` 的快照必须幂等；旧 revision 不得覆盖新状态。
8. catalog `id` 冲突不能“后注册覆盖”，应报告冲突并停止使用该别名路由。

## 6. 目标模块与 Seam

### 6.1 Worker：`PluginDirectory` 深模块

对调用方提供尽量小的 Interface：

```cpp
RegisterResult Register(const RegistrationClaim& claim);
bool Renew(const LeaseIdentity& lease);
bool Unregister(const LeaseIdentity& lease);
std::optional<PluginRoute> Resolve(const PluginId& pluginId) const;
bool CompareAndEvict(const RouteIdentity& route, EvictionReason reason);
WorkerPluginSnapshot Snapshot() const;
```

内部隐藏：反向 Handshake、代次生成、租约、function/catalog 索引、Channel 生命周期、健康状态转换和变更 revision。

### 6.2 Master：`WorkerPluginDirectory` 深模块

```cpp
ApplySnapshotResult Apply(const WorkerSnapshot& snapshot);
std::optional<WorkerTarget> Select(const PluginId& pluginId,
                                   const DispatchPolicy& policy) const;
std::vector<ModelAvailability> ListModels() const;
std::vector<AlgorithmAvailability> ListAlgorithms() const;
```

内部隐藏：Worker session、revision 去重、租约过期、plugin_id 反向索引、catalog 冲突和负载选择。

### 6.3 Adapter

- brpc 注册 Adapter：Proto ↔ 领域类型。
- brpc 执行 Adapter：领域 `WorkerTarget` ↔ endpoint Channel。
- SQLite 元数据 Adapter：持久化 `PluginDescriptor`，不承担可用性判断。
- Standalone Adapter：本地 Master 直接调用 Worker `PluginDirectory`，保持与分布式相同路由语义。

## 7. 分阶段整改路线

每个阶段都必须满足：新增有效测试、已有测试通过、clang-format、无新增警告、`./scripts/build.sh debug` 和 `./scripts/run_tests.sh` 通过后才能进入下一阶段。

### R0：锁定基线并修复当前 P0 路由错误

**计划状态：完成**

目标：用最小改动恢复当前分布式 `plugin_id` 路由正确性，并建立能防止回归的真实测试。

任务：

1. 新增失败测试，串起 `RpcJobExecutor → WorkerServiceImpl → 真实 WorkerComponent → Fake PluginRuntimeService`。
2. 证明未设置 `id` 时 proto3 默认 0 会覆盖 `plugin_id`。
3. 短期修复 `WorkerServiceImpl` 创建插件请求时显式设置 `id=-1`。
4. 检查所有 `PluginExecuteRequest` 构造点，统一初始化路由字段。
5. 修复 Worker SQLite 测试清理路径：当前创建 `data/plugins.db`，测试却删除 `plugins.db`。

主要文件：

- `src/worker/Service/WorkerServiceImpl.cpp`
- `src/common/Executor/RpcJobExecutor.cpp`
- `test/worker/unit/WorkerServiceImplTest.cpp`
- 新增 `test/worker/integration/DistributedPluginRoutingTest.cpp`
- `test/worker/CMakeLists.txt`

验收：

- 指定 `plugin_id` 时绝不会查询 catalog id 0。
- catalog id 0 的真实插件存在时也不能抢占显式 `plugin_id`。
- 测试必须使用真实 `WorkerComponent`，禁止通过覆写 `Execute()` 绕过路由逻辑。

建议提交：

1. `test(worker): 添加分布式插件路由回归测试`
2. `fix(worker): 修复proto默认id覆盖plugin_id`
3. `test(worker): 修复SQLite测试数据清理路径`

### R1：重构路由协议，消除哨兵值

**计划状态：完成，依赖 R0（已满足）**

目标：从协议类型层保证路由目标唯一且存在。

任务：

1. 在 `PluginExecuteRequest` 中将现有 `id=5`、`plugin_id=6` 纳入 `oneof route_target`，保持字段号不变以维持线协议兼容。
2. 在 `ExecuteJobRequest` 增加显式 catalog id 字段，并与现有 `plugin_id=5` 组成 `oneof route_target`；保留既有字段号。
3. Master 在进入 Dispatcher 前把 catalog id 解析为 plugin id；成功后下游只传 plugin id。
4. 解析失败时拒绝创建作业，不能创建后再异步失败。
5. 对同时提供、两者都未提供、catalog 冲突、未知 id 编写负例测试。
6. 为滚动升级保留一版旧请求兼容 Adapter，并记录删除版本。

主要文件：

- `src/common/Proto/plugin_runtime.proto`
- `src/common/Proto/scheduler.proto`
- `src/master/Service/MasterServiceImpl.cpp`
- `src/master/Service/JobDispatcher.cpp`
- `src/common/Executor/RpcJobExecutor.cpp`
- `src/worker/Service/WorkerServiceImpl.cpp`
- 相关单元与集成测试

验收：

- 代码不再依赖 `id=-1` 表达 absence。
- 任一跨进程转换均有 presence 测试。
- 新旧进程组合的兼容矩阵有测试或可执行验证脚本。

### R2：引入插件实例身份、代次和条件驱逐

**计划状态：完成，依赖 R1（已满足）**

目标：消除旧执行、旧健康检查、旧注销误删新实例的 ABA 问题。

任务：

1. `RegisterModelRequest` 增加 `instance_id`、`advertised_endpoint`、`metadata_digest`。
2. `RegisterModelResponse` 返回 `generation`、`lease_token`、`lease_ttl_ms`。
3. `PluginRoute` 从 `pluginId + port` 升级为完整 `PluginInstanceRoute`。
4. 注册表提供条件注销/驱逐；禁止只按 `plugin_id` 删除。
5. 健康探测和执行失败使用其开始时取得的 RouteIdentity 条件驱逐。
6. Channel 缓存从 `port` 键升级为 `advertisedEndpoint + instanceId + generation`。
7. 相同 endpoint 重注册时校验完整描述；完全一致才是幂等，不一致产生新代次或拒绝。

主要文件：

- `src/common/Proto/plugin_registry.proto`
- `src/worker/PluginManager/PluginRegistry.h/.cpp`
- `src/worker/PluginManager/PluginRegService.h/.cpp`
- `src/worker/WorkerComponent.h/.cpp`
- `src/plugins/ModelManager/RegistrationHelper.h/.cpp`
- `src/plugins/Host/PluginHostMain.cpp`

必须新增的竞态测试：

- 旧健康检查失败发生在新端口注册之后，新实例仍存在。
- 旧执行 RPC 失败发生在新实例注册之后，新实例仍存在。
- 旧进程发送 Unregister，返回 stale lease，新实例仍存在。
- 相同端口但不同实例/metadata 不被误判为幂等。
- function/catalog 索引在原子替换后无陈旧项。

### R3：插件→Worker 租约、续租与重启收敛

**计划状态：完成，依赖 R2（已满足）**

目标：Worker 重启后插件无需重启即可恢复注册，插件异常退出后路由在有界时间内消失。

任务：

1. 新增 `RenewModel` RPC，携带 `plugin_id + instance_id + lease_token + generation`。
2. 插件注册线程改为生命周期受控的可 join 线程，禁止 detach 后引用栈变量。
3. 第一次注册成功后继续周期续租；发现 Worker session 变化或 lease 无效时执行完整重注册。
4. 使用可中断条件变量等待，关停不再固定 sleep 100ms。
5. 优雅退出发送带 lease 的注销；异常退出依赖租约过期。
6. Worker 使用单调时钟判断过期，周期清理并产生一次 revision 变更。
7. 健康探测与租约职责分离：续租表示控制面存活，HealthCheck 表示执行面健康。

建议默认值：

- lease TTL：30 秒。
- renew interval：10 秒，加 10% 随机抖动。
- 连续 2 次 HealthCheck 失败才标记 unhealthy；租约到期直接移除。

验收场景：

- Worker 重启后 20 秒内恢复所有仍运行插件。
- 插件 `SIGKILL` 后 40 秒内从 Worker 和 Master 可用列表消失。
- Plugin/Worker 时钟墙钟跳变不影响租约。
- 关停过程无 detached thread、UAF 或固定长等待。

### R4：Worker→Master 快照与 plugin-aware 调度

**计划状态：完成，依赖 R2、R3（已满足）**

目标：多 Worker 异构插件集合下只调度到正确节点，并支持 Master 重启重建。

任务：

1. `RegisterWorkerRequest` 增加 `worker_instance_id`；Master 返回 `master_epoch` 或 session 标识。
2. 新增 `UpdateWorkerPlugins`/`ReportWorkerSnapshot` RPC，携带完整插件快照与单调 `revision`。
3. Worker 启动、插件变更、定时周期、Master epoch 改变时上报全量快照。
4. Master 新建 `WorkerPluginDirectory`，保存 Worker session、revision、插件索引和最后更新时间。
5. `WorkerRegistry` 不再只保存 algorithms；算法列表从插件描述聚合产生。
6. `DispatchChannelManager` 改为按 endpoint 缓存直连 Channel。
7. `JobDispatcher` 先调用 `Select(pluginId)`，再对选中 Worker 执行；业务层 unknown-plugin 触发快照失配处理和有限换节点重试。
8. `GetPluginsInfo`/`ListModels` 从 Master 聚合目录读取，不再随机查询一个 Worker。
9. `workers.list` 降级为发现/兼容设施，不再是插件路由事实源。

选择策略第一版：

- 过滤租约有效且健康的 Worker。
- 使用 round-robin 或 least-inflight；先实现 round-robin，接口预留负载数据。
- 同一次作业重试不得再次选择已失败 endpoint。
- 业务算法错误不可重试；明确的路由失配和传输错误允许换 Worker。

必须新增的系统测试：

- Worker A 只有插件 X、Worker B 只有插件 Y，各执行 100 次无错投。
- 两个 Worker 都有插件 X，停掉其中一个后持续成功。
- Master 重启但 Worker/Plugin 不重启，目录和执行能力自动恢复。
- 乱序/重复 WorkerSnapshot 不回滚状态。
- catalog id 冲突被报告且不能随机路由。

### R5：元数据持久化与实时状态一致性

**计划状态：完成，依赖 R2、R4（已满足）**

目标：消除 SQLite 与实时路由双真相，同时保留模型展示和审计能力。

任务：

1. 将数据库路径加入 YAML 配置，禁止依赖当前工作目录的 `data/plugins.db`。
2. 引入 RAII SQLite Connection/Statement Adapter 和明确的互斥策略。
3. 使用 nlohmann/json 序列化 algorithms，禁止手工拼 JSON 字符串。
4. 注册描述持久化失败时定义清晰策略：路由可用但状态标记 `metadata_degraded`，并重试；或注册整体失败。建议前者以保证执行面可用。
5. `ListModels` 只返回“持久化描述 + 当前有效 Worker availability”的聚合结果；历史记录单独提供管理接口，不混入实时模型列表。
6. Worker 启动时数据库内容不得直接恢复为可执行路由，必须等待实例重新注册。
7. Server 监听前完成数据库初始化和回调装配，关闭注册竞态窗口。
8. 增加 schema version 和迁移测试。

验收：

- Worker 重启后不会把陈旧数据库行展示为可执行模型。
- 并发 Register/Unregister/ListModels 无 SQLite 错误、异常逃逸或数据竞争。
- 数据库不可写时日志、指标和接口状态可观察，执行面策略符合设计。

### R6：注册安全、身份验证与网络寻址

**计划状态：完成，依赖 R2（已满足）**

目标：防止伪造注册、任意注销和反连 SSRF，同时支持真实多容器网络。

任务：

1. 使用 `advertised_endpoint` 替代裸 port，允许容器 DNS/IP；Worker 不再固定反连 `127.0.0.1`。
2. 反向 Handshake 必须严格比较 plugin id、instance id、version、algorithms、protocol version、metadata digest。
3. 第一阶段增加配置化共享密钥和 nonce/HMAC，注册、续租、注销全部认证。
4. 第二阶段为跨主机生产部署增加 TLS/mTLS Adapter；证书轮换进入部署文档。
5. 对 advertised endpoint 设置允许的 CIDR/DNS 后缀和端口策略，避免 Worker 被诱导扫描任意地址。
6. Master↔Worker 的注册、更新、注销同样需要身份验证，不能信任请求中的 endpoint 字符串。
7. 错误响应和日志使用中文，敏感令牌不得输出。

安全测试：

- plugin id/algorithms/digest 任一不匹配时注册失败。
- 无 token、错误 token、重放 nonce、旧 lease 注销均失败。
- 禁止 endpoint 不触发反向连接。
- 合法容器 hostname 能完成注册和执行。

### R7：插件 ABI、并发、超时与资源隔离

**计划状态：完成，可在 R4 后独立推进（依赖已满足）**

目标：让第三方算法接入契约可验证，并限制故障影响范围。

任务：

1. 定义 `DcpModelApiV1` 纯 C 结构，至少包含 `abi_version`、`execute`、`free_result`、`health_check`。
2. 输入输出采用 `(uint8_t*, size_t)` 或框架拥有的 buffer，禁止 `std::string`、STL 容器和异常跨 DSO。
3. 加载时先解析并验证 ABI 版本、结构大小和必需函数；未知签名直接拒绝。
4. 保留旧 `string_ref/cstr` Adapter 一个迁移周期，启动时输出明确弃用告警。
5. `IPlugin` C++ 虚接口定义编译器、标准库和 SDK 版本兼容矩阵，后续迁移到同样的 C ABI 或保持只在同工具链构建插件使用。
6. `ModelManagerService::Execute` 和 `PluginHostService::Execute` 捕获 `std::exception`/未知异常并转换错误；析构不得抛异常。
7. 每插件增加 `max_concurrency`、`max_queue_depth`、`max_payload_bytes`、`max_result_bytes`。
8. 默认并发 1；插件描述显式 `thread_safe=true` 后才允许大于 1。
9. 明确超时语义：客户端超时不等于算法取消。第一版标记实例 unhealthy 并交给外部 supervisor 重启；后续需要硬取消时采用每任务子进程，不在线程内强杀。
10. 部署层应用 cgroup/容器 CPU、内存、进程数限制，删除当前“声明但不执行”的资源字段或真正接入。

验收：

- ABI 版本错误和符号缺失在加载阶段确定失败，不进入未定义行为。
- 非线程安全测试算法在高并发请求下仍被串行调用。
- 超大输入、超大输出和队列满返回稳定错误码。
- 算法抛异常只导致本次请求失败，不终止宿主。

### R8：可观测性、文档、兼容清理和发布门禁

**计划状态：完成，R0-R7 已满足前置条件**

目标：让生产状态可诊断，让文档成为真实 Interface 的一部分。

指标：

- 当前 Worker/Plugin 实例数、租约年龄、过期/驱逐计数。
- 注册/续租/Handshake 成功率与延迟。
- 每 plugin id 的健康 Worker 数、inflight、选择和重试次数。
- 路由失配、旧 generation 操作、catalog 冲突计数。
- 插件执行延迟、业务错误、传输错误、超时、队列拒绝。
- SQLite 降级和快照 revision 落后情况。

日志字段：

`request_id`、`plugin_id`、`plugin_instance_id`、`worker_instance_id`、`generation`、`endpoint`、`revision`、`error_code`。禁止记录完整 payload 和认证信息。

文档整改：

- 重写 `docs/architecture.md`，删除 Worker 拉起插件、已不存在的 PluginWatcher/RuntimeManager 描述。
- 更新 `docs/plugin-dynamic-api.md`、`docs/source-modules.md`、`docs/developer-guide.md`、`docs/deploy-guide.md`。
- 统一 plugin id 长度；当前实现为 SHA256 前 16 字节，即 32 hex。
- 统一 ModelManager CLI 与“唯一 `--config`”表述。
- 为注册、续租、Master 重启、Worker 重启、滚动升级增加时序图。

发布门禁：

- 全量测试和 sanitizer 测试通过。
- x86_64、aarch64 Debug/Release 构建通过。
- 协议兼容矩阵通过。
- 故障注入场景通过。
- 文档中的命令在干净环境可执行。
- 旧协议和旧 ABI 删除前提供迁移统计，确认无旧客户端。

## 8. 跨阶段测试战略

### 8.1 单元测试

- 路由目标 presence 与转换。
- PluginDirectory 原子索引维护、代次、条件驱逐、租约过期。
- WorkerPluginDirectory revision、冲突检测、节点选择。
- 元数据序列化、数据库迁移和错误处理。
- ABI 校验、并发门控和大小限制。

### 8.2 集成测试

- 真实 brpc 链路 Master→Worker→Plugin。
- Plugin 注册/Handshake/续租/注销。
- Worker 快照上报与 Master 聚合。
- Standalone 和 Distributed 对相同输入具有相同路由行为。

### 8.3 系统/故障注入测试

- Master、Worker、Plugin 分别 `SIGKILL` 后恢复。
- 网络分区、超时、乱序快照、重复注册和端口复用。
- 异构 Worker 插件集合和滚动升级。
- 数据库不可写、损坏 JSON、错误 ABI、算法进程崩溃/卡死。

### 8.4 动态检查

- ASan/UBSan：核心与测试插件。
- TSan：若 brpc/bthread 工具链支持；否则用压力测试补充。
- 重复运行关键竞态测试至少 100 次。
- 长稳测试：持续注册/注销/执行至少 1 小时，无路由泄漏和 Channel 无界增长。

## 9. 总体验收标准

1. 两个 Worker 持有不同插件时，连续 1000 次调用零错投。
2. Master 重启后不重启 Worker/Plugin，30 秒内恢复完整模型目录和执行能力。
3. Worker 重启后不重启 Plugin，30 秒内恢复路由。
4. 旧健康检查、旧执行失败和旧注销均无法移除新实例。
5. Plugin `SIGKILL` 后在 `lease TTL + 一个清理周期` 内不可再被调度。
6. SQLite 陈旧记录不会被报告为在线模型。
7. 身份不匹配或未认证注册无法改变路由状态。
8. ABI 错误在加载阶段失败；算法异常不越过宿主 RPC Interface。
9. 所有新增错误路径有中文错误信息、结构化日志和指标。
10. 全量构建测试、格式化、警告、双架构验证满足 AGENTS.md。

## 10. 迁移与回滚策略

1. Proto 只新增字段或将既有字段纳入 wire-compatible `oneof`，不复用字段号。
2. R2-R4 期间新服务端同时接受旧注册和新租约注册，但旧注册标记为 legacy，并设置较短 TTL。
3. Worker 快照上线后，Master 先影子构建新索引，对比旧 rr 选择但不用于生产；指标稳定后切换。
4. 切换后保留配置开关，可临时回退旧分发，但仅用于紧急恢复，不长期维持两套逻辑。
5. 新 ABI Host 同时加载 v1/v2；插件迁移完毕后根据使用指标删除 v1。
6. 每阶段采用可独立回滚的小提交，数据库 schema 迁移必须向前兼容上一版本。

## 11. 风险与控制

| 风险 | 影响 | 控制措施 |
|---|---|---|
| Proto 源码兼容变化 | 多进程无法滚动升级 | 双读/双写、兼容矩阵、保留字段号 |
| plugin-aware 调度改动过大 | 执行链路回归 | 影子索引、先测试后切换、按 endpoint Channel Adapter |
| 租约参数过短 | 短暂抖动导致误驱逐 | TTL/renew 比例、抖动、连续失败阈值 |
| 租约参数过长 | 死实例残留 | 指标监控、HealthCheck 辅助、可配置 TTL |
| SQLite 迁移失败 | 元数据丢失/服务降级 | schema version、备份、幂等迁移、实时执行不依赖历史行 |
| 旧算法不支持新 ABI | 迁移周期长 | 兼容 Adapter、清单告警、逐插件验收 |
| 认证影响现有部署 | 插件无法注册 | 先可选审计模式，再强制模式，提供密钥部署向导 |

## 12. 建议工作包与依赖

```text
R0 路由热修复
 └─ R1 显式路由协议
     └─ R2 实例身份/条件驱逐
         ├─ R3 Plugin→Worker 租约
         ├─ R4 Worker→Master 快照与调度
         └─ R6 注册安全
             └─ R5 元数据一致性（同时依赖 R4）

R7 ABI/运行时硬化（R0 后可独立开发，R4 后集成）
R8 可观测性/文档/发布门禁（贯穿所有阶段）
```

建议不要把 R0-R8 合并成一个大 PR。每个阶段拆成 2～6 个可独立审查、可回滚的小提交；任何阶段未通过完整构建测试不得开始删除兼容路径。

## 13. 规划过程错误记录

| 错误 | 尝试次数 | 处理结果 |
|---|---:|---|
| 沙箱内全量测试无法绑定 `127.0.0.1:0` | 1 | 确认为环境限制；沙箱外重跑 Worker 组件测试 8/8 通过 |
| 沙箱内构建无法更新 Conan 缓存时间戳 | 1 | 获批后在沙箱外构建成功 |
| `check-complete.sh` 从仓库根目录运行时不识别 scoped plan | 1 | 记录技能脚本限制，改在规划子目录内执行校验 |

## 14. 下一步执行入口

开始实施时先读取本文件、`findings.md` 和 `progress.md`，把 R0 状态改为“实施中”，严格执行测试先行：先添加能暴露 `id=0` 覆盖问题的真实分布式失败测试，再修改产品代码。
