# 发现与决策

## 需求
- 用户要求完整执行 V3 方案，而非仅评审或继续修改文档。
- 方案基线为 `9c3500c`，V3 文档提交为 `d3acfa6`。
- 遵守项目 C++17、Proto 统一编译、Conan 2、逐阶段构建测试和中文提交规范。

## 研究发现
- 9c3500c 已有 HTTP→Master→Worker→Plugin 同步 Calculate 链、route-key HTTP、404/503 路由区分、Worker/Plugin instance fencing 和 Worker 本地 capacity gate。
- 真正增量包括 v2 Proto seam、Probe、注册线性化、ReportPlugins、原子 WorkerReservation、有界 JobExecutor、cpp-httplib 和 PluginKey v5。
- 默认 `scripts/build.sh` 自动使用 `.offline-env/conan-home` 并设置 `DCP_OFFLINE=1`；当前离线缓存没有 cpp-httplib。
- V3 已冻结新 async 为单次 Worker.Calculate：受理前队列满返回 503，受理后传输失败将 Job 标记 Failed，不自动重试。
- R06～R09 需双报 legacy Snapshot；R10 与旧发现 HTTP 同时删除其字段链和 adapter。
- 上一轮文档验证：Debug 构建通过，全量 50/50 测试通过。

## R09.1 审查结论（V3.5 修订版 = 正式设计合同）
- V3.4 的 12 个执行缺口在 V3.5 全部闭环；V3.5 修订版只补 4 项合同细节。
- /plugins JSON 形态由 MessageToJsonString（preserve_proto_field_names=true）决定：enum 输出枚举名字符串（MODEL/HOST）、int64 输出字符串、proto3 默认值字段省略（空 subtype 不输出）。R10 手工构造必须复现同一形态。
- 根 conanfile.py 只有 requires + test_requires，无根级 build_requires；verify.sh 静态入口为两者，完整闭包=fresh conan-home + --no-remote 全 graph。
- RuntimeDb "stale owner PID" 唯一语义 = runtime_meta.owner_pid（Master/Standalone 进程归属），不是 Plugin PID。
- PluginType 文本映射固定复用 PluginTypeName()/ParsePluginType()（"model"/"host"），与 HTTP "MODEL"/"HOST" 是两个边界。
- C09.1-01 开始执行：/plugins 唯一 discovery；WorkerService::ListReportedPlugins 更名 ListPlugins。

- 规划文件当前位于仓库根目录且未被 `.gitignore` 忽略；阶段提交必须显式指定文件，避免混入提交。
- `MasterHttpServiceTest.cpp` 与 `test_http_e2e.sh` 已提供 HTTP 基建，R00 应补充缺失合同而不是新建第二套测试服务器。
- Conan 依赖统一经 `DcpDependencies.cmake` 的 target/alias 传播；cpp-httplib 也必须遵守该入口。
- 现有 `JobServiceTest` 已覆盖 `kIndeterminate`、原请求重试、最大 backoff、异常 containment 和 reconcile 竞态，可直接作为 R08 前旧 async characterization，不必重复造测试。
- 现有 HTTP 测试覆盖 route-key calculate/jobs、legacy 校验、query、transport 503、method/path 和旧 algorithms；R00 仍需补足 Content-Type/响应字段精确合同以及 cpp-httplib 编译 target 合同。
- `DcpDependencies.cmake` 当前通过 Conan `find_package(CONFIG)` 后建立 `dcp::` 别名；cpp-httplib 应增加实际 recipe target 的项目别名。
- `RouteWorkerTestServer` 是头文件内实现，没有对应 `.cpp`；同步成功固定返回 message=`计算成功`、result.accepted=true，可用于精确响应字段 characterization。
- R00 请求 Content-Type 合同可在现有 Master HTTP 集成测试中用缺失、`application/json`、`text/plain` 三种请求验证，无需依赖 brpc 响应 header getter。
- 新 characterization 验证当前三种 Content-Type 均接受；成功 JSON 恰有 `message/status/result`，默认值 `code` 与空 `job_id` 被 protobuf JSON 省略。
- HTTP 测试产生既有 RuntimeDb 无效 Plugin 投影 warning，但无编译 warning 且测试通过；该运行态 warning 来自现有测试 fixture 缺少运维字段，不属于 R00 合同变更。
- R00 已在 Debug/Release 两种配置下离线构建成功，全量测试均为 51/51；提交为 `b4e8f4d`。
- R01 只建立静态复合身份能力：`PluginKey(type, subtype, id)`、`PluginInfo`、统一 subtype 校验/route key、Schema v5、Resolver 与部署路径；生产数据仍强制 `subtype == ""` 且 id 全局唯一，直到 R12 才启用新数据形态。
- Schema v5 主键为 `(type, subtype, id)`，迁移必须把 v4 `(plugin_type, plugin_id)` 精确映射为 `(plugin_type, '', plugin_id)`，并保留 name/package_version/enabled。
- 当前 `PluginKind`/`PluginIdentity` 位于 Plugin Process 私有 `Core/PluginTypes.h`，但 R01 复合键将被 Master、Worker、Plugin、HTTP 和部署共同消费，应下沉为不依赖 protobuf 的窄公共领域目标，Plugin 私有类型改为复用它。
- 当前 Resolver 只接受 Schema v4，并查询 `plugin_id/plugin_type`；生成器、迁移器和测试都硬编码五列 v4 合同，R01 必须同阶段切至 `type/subtype/id` 六列 v5。
- 当前部署安装逻辑仍有 `${PREFIX}/plugins/${plugin_id}` 平铺路径，脚本与包测试是复合安装路径改造的主要入口；需要先确认 package archive 内目录布局和 uninstall 参数合同，避免只改一侧。
- 实际发布包中的 `plugins/models`、`plugins/hosts` 是两类 Host runtime 容器，并不是具体逻辑 Plugin 安装目录；启动/停止以 `conf/plugins/{models,hosts}/{instance}.yaml` 和实例名 pidfile 驱动。R01 不能把这些容器名称机械改成 PluginKey，必须为逻辑包路径新增明确能力并保留 Host runtime 的职责分离。
- 公共身份模块采用 `dcp::PluginType/PluginKey/PluginInfo`，提供统一 subtype 校验、`MakeRouteKey` 与 `MakePluginRelativePath`，不依赖 protobuf；非法 id/subtype 在派生边界抛出 `std::invalid_argument`。
- `PluginIdentityResolver` 的实际最小运行输出是 `PluginInfo{PluginKey,name}`；`package_version` 只作为静态查询条件，不再复制进运行时描述，避免无消费者字段。
- v5 迁移器保留既有一致性副本、完整性检查、源版本备份和原子替换，并将版本图扩为 v2→v3→v4→v5；v4 记录精确映射到空 subtype。
- 正式包 installer 原先只复制 `plugins/*` 下两层文件，无法承载 `plugins/type/subtype/id`；改为从 plugins 根递归保留相对路径后，既兼容现有 Host runtime 容器，也支持复合逻辑包路径。
- R01 采用“能力先存在、数据后启用”：公共类型、Schema 主键和部署路径已能表达非空 subtype 与跨 subtype 重复 id；Resolver 及正式基线生成器继续拒绝这两种数据，R12 才解除门禁。
- HostExecutor 的离线单元测试允许未解析的 id=0 身份；严格 `MakeRouteKey` 只适用于有效静态身份，因此合同摘要对无效离线身份保留空 route_key，对正式身份仍使用统一派生函数。
- R01 最终 Debug/Release 均构建成功，两套全量测试均为 52/52；Shell/Python 静态检查与 `git diff --check` 通过。
- R02 的 `dcp.worker.v2` 同时承载 WorkerExecution 与 PluginRegistration 两条 seam，但生成源分别位于两个 Proto 文件；合并到一个 `dcp_protocol_worker_v2` target 后无重复 Descriptor。
- 五个 v2 Proto 使用全新 package/FQN，旧 `dcp::protocol` 与四个新 target 可同时链入一个测试二进制；服务 Descriptor 与序列化合同 5/5 通过。
- R02 保持 add-only：四个新 target 目前仅由协议合同测试消费，生产 Master/Worker/Plugin 均未链接；Debug/Release 全量均为 53/53。
- brpc 1.12.1 的 `Server::AddServiceInternal` 同时维护 FQN map 和 `ServiceDescriptor::name()` 短名 map；package 不同但短服务名相同仍会报 `Conflict service name`。因此 v2 的 Plugin/Worker 执行服务必须使用 `PluginRuntimeV2Service`、`WorkerExecutionV2Service`，否则无法与 v1 在同端口 Add→Switch。
- R03 将同步执行的准入、容量、Executor、JSON object 校验和结果预算收敛到协议无关 `PluginRuntime::Calculate`；v1 只保留 Struct 输出适配，v2 原样返回已校验 JSON 文本。
- Plugin 进程同端口同时暴露 v1 Runtime 和 v2 Adapter，旧注册会话仍运行；新 `PluginRegistrationClientV2` 只是可测试的单次调用 seam，等待 R04 Worker Provider 就绪后切换会话。
- R03 Debug/Release 均构建成功，两套全量测试均为 55/55；Plugin 模块 14/14。
- Worker 旧 `PluginLeaseToken` 的 lease deadline 不是身份组成部分，且会在正常续租后变化；R04 将其单线演进为只含 `endpoint + instance_id` 的 `RuntimeToken`，所有延迟健康结果、失败驱逐和心跳均按这两个字段条件修改。
- endpoint owner 是 Worker 生命周期内的持久不变量：实例被注销、超时或健康驱逐时只删除 runtime，不释放 endpoint 对应的 PluginKey；仅 Worker `Clear` 时清空 owner。相同 endpoint 只允许同 PluginKey 的新 instance 原子替换。
- R04 迁移窗口需要旧注册补齐 `contractDigest/modelInfoJson/capabilities/processId/protocolVersion`，v2 Register 提供权威 `PluginInfo`。Directory 对同一 instance 的空 subtype 旧身份进行一次性升级并重建 route 索引，随后 endpoint owner 固化完整 PluginKey。
- v2 Register 的“校验请求→反向 Probe→身份精确比对→ReplaceVerified”由进程级单个 `bthread::Mutex` 完整串行化；延迟旧请求若到达新 runtime，会因 Probe instance 不匹配被拒绝，并发旧请求也不能在新请求完成后反向覆盖。
- ModelHost/PluginHost 迁移会话先发旧 Register 写入 legacy Snapshot 元数据，再发 v2 Register；注册成功后仅发送 v2 Heartbeat，不再使用旧 RenewLease/Unregister 修改在线状态。真实 ModelHost 集成测试在 100ms Worker 租约下跨多个周期保持在线。
- R04 新增 Worker v2 注册 Service 与实际 Plugin Probe Client，Worker 同端口暴露 v1/v2 注册入口；Debug/Release 均构建成功，两套全量测试均为 57/57。
- R05 新 `WorkerExecutionV2Rpc` 是薄协议 Adapter：WorkerProbe 在 Master 注册前可读 instance/capacity，Calculate 在 Ready 后直接委托现有 `TaskService::Calculate`，没有复制路由或容量逻辑。
- Worker→Plugin 同步调用已切到 v2 `PluginRuntimeV2Service.Calculate` 并固定 `max_retry=0`；旧 Start/Get consumer 继续使用 v1，等待 R09 删除。
- 同步 Plugin 传输失败会按 `RuntimeToken{endpoint,instance_id}` 条件淘汰，避免不可达实例继续被选择，同时不允许陈旧失败删除 replacement。
- R05 Debug/Release 均构建成功，两套全量测试均为 58/58。
- R06 的 Master v2 Register 在独立注册互斥域内执行 WorkerProbe→身份/capacity 精确比对→提交；Probe 等待期间不持有 WorkerService 状态锁，同 instance 幂等注册也必须重新 Probe。
- Worker v2 状态以 Heartbeat TTL 判活，ReportPlugins 只替换当前 Worker instance 的完整逻辑 Plugin 集合；陈旧 Heartbeat/Report、legacy Register/Snapshot 都不能覆盖 v2 instance 或 Plugin 投影。
- Worker 使用单个控制面 bthread 串行 Heartbeat、dirty ReportPlugins 与迁移期 legacy Snapshot；报告失败保留 dirty，逻辑集合未变化时合并通知，会话恢复后清空指纹并强制重报。
- R06 Debug/Release 均构建成功，两套全量测试均为 59/59；Standalone E2E 已验证 Master v2 Provider、Worker Probe/Register、Heartbeat/ReportPlugins 实际链路。
- R07 以 `shared_ptr<WorkerSlot>` 固定实例生命周期，以 atomic active 支持锁外 RAII 释放；Worker replacement 只替换索引中的 slot，旧 Reservation 不会递减新实例容量。
- `ReserveWorker()` 只读取 v2 Heartbeat/ReportPlugins/注册 capacity，在同一 WorkerService 临界区完成候选过滤、负载选择和 active++；旧 Snapshot 的 active/max 不再参与同步 Calculate 路由。
- 生产 Master 同步 consumer 已切到独立 `WorkerClient` 的 v2 Calculate，Controller 固定 `max_retry=0`；旧 `WorkerTaskClient::CalculateTask` 已无生产消费者，等待 R09 连同旧协议删除。
- `JobService::Calculate` 仅委托唯一执行入口 `Run`；Run 持有 Reservation 跨越 RPC，并在 transport failure 时按旧 endpoint+instance 条件失效，replacement 不受陈旧结果影响。
- R07 Debug/Release 均构建成功，两套全量测试均为 60/60；HTTP 与 Standalone E2E 已通过 v2 同步执行链。
- R08 的异步受理边界位于 `JobExecutor::TrySubmit`：队列满时删除刚创建的 Pending 并返回 503；一旦 TrySubmit 成功，后续 Worker 失败只能写入可查询的 Failed 终态。
- 新异步 Job 不预绑定 Worker；执行线程进入 `Run` 时才原子预留当前可用实例，Reservation 覆盖完整单次 Calculate 调用，且不进行透明换 Worker 或自动重试。
- 旧 `StartTask/GetTask`、`JobEvent` 相关类型与 Adapter 在 R08 后仅为迁移残留，`MasterApp/JobService/HttpGateway` 生产链已无 Start/Get/reconcile 消费者，可在 R09 删除。
- 独立运行测试入口具备回环套接字权限；把构建与测试拼成一条 shell 链会使测试段落落入受限沙箱并产生批量 `Operation not permitted` 假失败，后续必须分别调用项目入口。
- R08 Debug/Release 均构建成功，两套全量测试均为 61/61；真实 HTTP 队列饱和测试确认第三个请求返回 503/2002 且无 `job_id`。
- R09 删除旧执行协议后，Release 目录重新生成 Proto 并成功构建，证明生产源码不依赖 Debug 目录残留的旧生成头文件。
- v2 Plugin 注册先于临时 legacy 元数据补全完成，双报窗口会短暂出现只有 PluginKey/名称的实例；legacy Snapshot 必须跳过未补全项并等待下一次 dirty 上报，不能将中间态升级为 Worker 永久失败。
- R09 后 Master 唯一路由状态来自 `RegisterWorkerV2 + ReportPlugins + ReserveWorker`；legacy Snapshot 只保存旧发现接口所需的详细模型/算法元数据，不维护负载或 route 索引。
- Plugin 心跳超时是本地存活检测策略，不再由旧 Register 响应下发 Lease TTL；Plugin 配置只保留 `heartbeat_interval_ms`，Worker 配置使用 `plugin_heartbeat_timeout_ms`。
- R09 Debug/Release 均构建成功，两套全量测试均为 56/56；Standalone/Distributed Release 包构建成功。

## 技术决策
| 决策 | 理由 |
|------|------|
| 使用现有 `WorkerRouteSelectionStatus` | 避免新增等价 `ReserveStatus` |
| v2 Adapter 委托现有同步实现 | 保持单一业务执行逻辑 |
| 两段 Calculate RPC 设置 `max_retry=0` | 避免非幂等计算被底层自动重试 |
| R00 先做 characterization 和依赖预置 | 后续重构需要稳定外部合同与离线构建 |
| 条件状态修改沿用/演进现有 token | 避免第二套 Plugin Directory fencing |
| endpoint owner 只在 Worker Clear 时释放 | 避免 endpoint 被不同 PluginKey 复用造成身份漂移 |
| 迁移会话旧 Register + v2 Register/Heartbeat | 保留 R06 前旧快照元数据，同时把持续状态修改切到新协议 |
| R00 测试扩展现有 Master HTTP/JobService 测试 | 复用已验证端口、RPC 和生命周期基建 |
| R06 新旧 Plugin 投影分离存储 | legacy Snapshot 只维持旧发现接口，不能反向覆盖 v2 路由身份 |
| 异步 Job 在执行线程内预留 Worker | 避免排队期间长期占用容量，同时保持 sync/async 共用唯一 Run 实现 |
| 队列拒绝删除未受理 Pending | HTTP 503 表示未受理，查询面不得留下无法执行的永久 Job |

## 遇到的问题
| 问题 | 解决方案 |
|------|---------|
| V1/V2 文档仍未跟踪 | 保留不动，只提交当前阶段明确文件 |
| 首次 Conan 下载被沙箱阻止 | 经用户授权后下载成功，随后立即重新禁用 remote |
| 更新规划文件时补丁上下文不匹配 | 重新读取当前内容后使用精确上下文更新 |
| 读取不存在的 `RouteWorkerTestServer.cpp` | 确认实现全部位于同名头文件，后续只读取真实文件 |

## 资源
- `docs/DCP_协议HTTP执行链_整改设计与实施方案_V3_基于9c3500c.md`
- `AGENTS.md`
- `conanfile.py`
- `scripts/build.sh`
- `scripts/run_tests.sh`
- `scripts/build/prepare_source_cache.sh`

## 外部资料发现
- 2026-08-15 再次核对 ConanCenter 官方 recipe 页面：当前列出的最新版本为 `cpp-httplib/0.47.0`，header-only，recipe revision 为 `add6673ff352c26898ed2650453e706e`。
- 外部页面不提供可直接采信的项目 CMake target 名；仍需通过实际 Conan CMakeDeps 输出验证。
- 已把 `cpp-httplib/0.47.0` recipe/package 灌入 `.offline-env/conan-home`，并重新禁用 conancenter remote。
- 实际 recipe `package_info()` 导出 `cmake_file_name=httplib`、`cmake_target_name=httplib::httplib`；默认关闭 TLS/压缩，Linux 传播 `pthread` 与 `anl`。

---
*每执行2次查看/浏览器/搜索操作后更新此文件*
