# 进度日志

## 会话：2026-08-15

### R00：基线对账、合同冻结与依赖预置
- **状态：** completed（`b4e8f4d`）
- 执行的操作：
  - 读取 V3、实施、文件规划和 C++ 工程规范。
  - 创建 R00～R12 持久化任务计划。
  - 记录基线能力、迁移约束和未跟踪文件边界。
  - 核对现有 HTTP 测试、CTest 注册、Conan/CMake 依赖入口和离线缓存脚本。
  - 确认旧 async reconcile characterization 已有充分单元测试，R00 不重复建设。
  - 确认 R00 主要新增测试缺口为 HTTP Content-Type/字段合同与 cpp-httplib target 编译合同。
  - 从 ConanCenter 官方页面复核 `cpp-httplib/0.47.0` 为当前最新 recipe。
  - 经授权下载 cpp-httplib 到默认离线 Conan home，并重新禁用 conancenter。
  - 从本地 recipe 验证实际 CMake target 为 `httplib::httplib`。
  - 确认 RouteWorker 测试服务为 header-only，并提取同步成功的精确响应合同。
  - 先加入 httplib CMake/test 合同，在 Conan 图未声明依赖时得到预期配置失败（TDD red）。
  - 在 `conanfile.py` 精确固定 `cpp-httplib/0.47.0`，Debug 离线构建转绿并确认 CMakeDeps target。
  - 新增 HTTP Content-Type/精确响应字段 characterization test。
  - 对两处测试 C++ 执行 clang-format，并确认无无关格式化 churn、`git diff --check` 通过。
  - 完成 Debug/Release 离线构建与两套全量测试；两者均为 51/51 通过。
  - 复核 conancenter 保持禁用，离线缓存包含 cpp-httplib recipe revision 与二进制包。
  - 仅提交 R00 的 5 个产品文件，未纳入用户现有 V1/V2 文档和规划日志。
- 创建/修改的文件：
  - `task_plan.md`
  - `findings.md`
  - `progress.md`

## 测试结果
| 测试 | 输入 | 预期结果 | 实际结果 | 状态 |
|------|------|---------|---------|------|
| 上一轮 Debug 构建 | `./scripts/build.sh debug` | 构建成功 | 成功 | PASS |
| 上一轮全量测试 | `./scripts/run_tests.sh` | 全部通过 | 50/50 通过 | PASS |
| R00 Debug 构建 | `./scripts/build.sh debug` | 离线解析 httplib 并构建成功 | 成功，生成 `httplib::httplib` | PASS |
| R00 Debug 全量测试 | `./scripts/run_tests.sh` | 全部通过 | 51/51 通过 | PASS |
| R00 Release 构建 | `./scripts/build.sh release` | 离线解析 httplib 并构建成功 | 成功，生成 `httplib::httplib` | PASS |
| R00 Release 全量测试 | `./scripts/run_tests.sh release` | 全部通过 | 51/51 通过 | PASS |
| httplib 编译合同 | `dcp_master_http_dependency_test` | Server API 可用 | 1/1 通过 | PASS |
| HTTP characterization | `MasterHttpServiceTest.CalculateContentTypeAndResponseContract` | 三种 Content-Type 与精确字段保持 | 1/1 通过 | PASS |
| R01 公共身份 red | `./scripts/build.sh debug` | 缺少实现时失败 | 缺少 `dcp::plugin_identity` target | EXPECTED FAIL |
| R01 公共身份测试 | `dcp_common_plugin_identity_test` | subtype、route、路径、排序合同通过 | 5/5 通过 | PASS |
| R01 Schema v5 red | `test_generate_plugin_db.py` | 旧实现不满足 v5 合同 | 11 个失败/错误 | EXPECTED FAIL |
| R01 Schema v5 | `test_generate_plugin_db.py` | 生成、v2/v3/v4 迁移、约束、功能门禁与原子性通过 | 18/18 通过 | PASS |
| R01 Plugin 模块 | `./scripts/run_tests.sh --suite plugin` | Resolver 与 Host 全链通过 | 12/12 通过 | PASS |
| R01 包安装 | `test_package_install.py` | v5 资产、升级与复合路径通过 | 8/8 通过 | PASS |
| R01 Debug 构建 | `./scripts/build.sh debug` | 无编译错误或警告 | 成功 | PASS |
| R01 Debug 全量测试 | `./scripts/run_tests.sh` | 全部通过 | 52/52 通过 | PASS |
| R01 Release 构建 | `./scripts/build.sh release` | 无编译错误或警告 | 成功 | PASS |
| R01 Release 全量测试 | `./scripts/run_tests.sh release` | 全部通过 | 52/52 通过 | PASS |
| R02 Proto 合同 red | `./scripts/build.sh debug` | 新 target/生成头不存在时失败 | 缺少 `common_v2.pb.h` | EXPECTED FAIL |
| R02 Proto 合同 | `dcp_common_protocol_v2_contract_test` | 字段、FQN、服务与新旧共存合同通过 | 5/5 通过 | PASS |
| R02 Debug 构建 | `./scripts/build.sh debug` | 五个 Proto、四个 target 无警告构建 | 成功 | PASS |
| R02 Debug 全量测试 | `./scripts/run_tests.sh` | 全部通过 | 53/53 通过 | PASS |
| R02 Release 构建 | `./scripts/build.sh release` | 五个 Proto、四个 target 无警告构建 | 成功 | PASS |
| R02 Release 全量测试 | `./scripts/run_tests.sh release` | 全部通过 | 53/53 通过 | PASS |
| R03 Provider/Client red | `./scripts/build.sh debug` | 缺少 Adapter/Client 时失败 | 两个新头文件不存在 | EXPECTED FAIL |
| R03 v2 Adapter | `dcp_plugin_runtime_v2_adapter_test` | Probe、共享执行与失败映射通过 | 4/4 通过 | PASS |
| R03 v2 Client | `dcp_plugin_registration_client_v2_test` | Register、Heartbeat、拒绝与传输失败通过 | 4/4 通过 | PASS |
| R03 Plugin 套件 | `./scripts/run_tests.sh --suite plugin` | v1/v2 Provider 同端口共存，旧链不回归 | 14/14 通过 | PASS |
| R03 Debug 构建 | `./scripts/build.sh debug` | 无编译错误或警告 | 成功 | PASS |
| R03 Debug 全量测试 | `./scripts/run_tests.sh` | 全部通过 | 55/55 通过 | PASS |
| R03 Release 构建 | `./scripts/build.sh release` | 无编译错误或警告 | 成功 | PASS |
| R03 Release 全量测试 | `./scripts/run_tests.sh release` | 全部通过 | 55/55 通过 | PASS |
| R04 Directory/API red | `./scripts/build.sh debug` | 新 API 缺失时失败 | 缺少 `PluginInfo/RuntimeToken/ReplaceVerified/Touch/Remove` | EXPECTED FAIL |
| R04 Directory v2 | `dcp_worker_plugin_directory_v2_test` | replacement、owner、陈旧操作与迁移补全通过 | 5/5 通过 | PASS |
| R04 注册线性化 | `dcp_worker_plugin_registration_v2_rpc_test` | Probe mismatch、旧心跳、延迟旧请求、并发反向完成通过 | 4/4 通过 | PASS |
| R04 真实 Provider 链 | `dcp_model_host_worker_registration_test` | v1 元数据 + v2 Probe/Register/Heartbeat，跨租约周期在线 | 1/1 通过 | PASS |
| R04 Debug 构建 | `./scripts/build.sh debug` | 无编译错误或警告 | 成功 | PASS |
| R04 Debug 全量测试 | `./scripts/run_tests.sh` | 全部通过 | 57/57 通过 | PASS |
| R04 Release 构建 | `./scripts/build.sh release` | 无编译错误或警告 | 成功 | PASS |
| R04 Release 全量测试 | `./scripts/run_tests.sh release` | 全部通过 | 57/57 通过 | PASS |

## 错误日志
| 时间戳 | 错误 | 尝试次数 | 解决方案 |
|--------|------|---------|---------|
| 2026-08-15 | Conan 访问 center2.conan.io 被网络沙箱阻止，代理连接报 `Operation not permitted` | 1 | 已禁用 remote；改用授权后的精确安装命令 |
| 2026-08-15 | 更新 findings/progress 的补丁上下文不匹配 | 1 | 重新读取文件并精确更新 |
| 2026-08-15 | 尝试读取不存在的 RouteWorkerTestServer.cpp | 1 | 确认实现位于头文件，停止查找不存在源文件 |
| 2026-08-15 | R00 red：CMake 找不到 httplibConfig.cmake | 1 | 预期失败；随后在 conanfile.py 精确固定 cpp-httplib/0.47.0 |
| 2026-08-15 | 首次追加 Debug 全量结果的空补丁无有效 hunk | 1 | 重新读取进度文件并精确插入测试记录 |
| 2026-08-15 | R01 red：CMake 找不到 `dcp::plugin_identity` | 1 | 预期失败；随后新增公共身份窄目标并转绿 |
| 2026-08-15 | 一次新增公共身份文件的补丁上下文与 CMake 顶部不匹配 | 1 | 读取文件顶部后使用准确锚点重新应用 |
| 2026-08-16 | 上一轮构建会话在用户继续前已失效 | 1 | 重新运行同一 Debug 构建并获取真实编译错误 |
| 2026-08-16 | ModelHostMain 仍读取已删除的 `identity.pluginId` | 1 | 改为 `identity.key.id` 后继续构建 |
| 2026-08-16 | PluginTypesTest 在嵌套命名空间找不到 `PluginKey` | 1 | Plugin 私有兼容层显式别名到公共 `dcp::PluginKey` |
| 2026-08-16 | Debug 全量测试中离线 Host 的 id=0 被严格 route_key 派生拒绝 | 1 | 仅对有效静态身份派生 route_key，保留离线执行器原有空身份行为；聚焦测试与全量测试转绿 |
| 2026-08-16 | 原 Release 测试会话在恢复时已失效 | 1 | 重新执行完整 Release 测试并取得 52/52 结果 |
| 2026-08-16 | 新客户端聚焦测试在受限沙箱内无法监听回环端口 | 1 | 使用已授权的项目 Plugin 测试套件运行，同一测试 4/4 通过 |
| 2026-08-16 | brpc 拒绝同短名的 v1/v2 `PluginRuntimeService` 同端口注册 | 1 | v2 Plugin/Worker 执行 Service 显式增加 `V2` 后缀，并同步修订 V3 FQN 合同 |
| 2026-08-16 | ModelHost 回环集成测试在受限沙箱内创建 socket 报 `Operation not permitted` | 1 | 按权限规则在沙箱外运行同一精确测试，v2 注册与心跳验证通过 |

## 五问重启检查
| 问题 | 答案 |
|------|------|
| 我在哪里？ | R01：PluginKey / Schema v5 / 部署键 |
| 我要去哪里？ | R01～R12 完整整改与最终发布验证 |
| 目标是什么？ | 完整执行 V3 且每阶段可构建、可测试、可回滚 |
| 我学到了什么？ | 见 `findings.md` |
| 我做了什么？ | 已完成 R00；R01 公共身份模块和首批测试已转绿 |

### R01：PluginKey / Schema v5 / 部署键
- **状态：** completed（`c15bd74`）
- 执行的操作：
  - 盘点公共身份类型、v4 Schema/迁移、Resolver 与 package/install/uninstall 路径。
  - 先注册公共身份测试，确认因缺少 `dcp::plugin_identity` target 得到预期 CMake red。
  - 新增无 protobuf 的公共 `PluginKey`/`PluginInfo`、subtype 校验、route_key 和部署相对路径派生能力。
  - 公共身份 5 项单元测试已转绿。
  - Schema/迁移测试先切到 v5，旧实现出现预期 11 个失败/错误；加入 `004_to_005.sql` 并重构生成器、迁移器后 18/18 转绿。
  - Resolver 改为读取 `type/subtype/id` 并返回 `PluginInfo`；ModelHost/PluginHost 统一用 `MakeRouteKey`。
  - R01 保持能力与启用分离：Schema/公共类型允许复合键，Resolver 与正式数据库生成仍拒绝非空 subtype 和跨 subtype 重复 id，留待 R12 开门。
  - Plugin 模块 12/12 通过，Debug 全量构建通过。
  - 发布包携带 v5 数据库和完整迁移链；安装器递归保留复合 PluginKey 路径，包安装测试 8/8 通过。
  - C++ 已 clang-format；diff、Shell 语法和 Python 编译静态检查通过。
  - Debug/Release 构建成功，两套全量测试均为 52/52 通过。
- 下一步：提交 R01，进入 R02 新 Proto target 只新增。

### R02：新 Proto target 只新增
- **状态：** completed（`5f2f7aa`）
- 执行的操作：
  - 重新读取 V3 §5、§10～§18、§55～§66，冻结五个文件、四个 generated target、四个 Service 和最小字段合同。
  - 先新增新协议合同测试并链接尚不存在的四个 v2 target，确认缺少 `common_v2.pb.h` 的预期构建失败。
  - 新增 `common_v2`、`master_control_v2`、`worker_execution_v2`、`plugin_registration_v2`、`plugin_runtime_v2` 五个 Proto。
  - 建立 `dcp_protocol_common_v2/master_v2/worker_v2/plugin_v2` 四个独立 generated target；旧 `dcp::protocol` 保持不变。
  - 合同测试把旧、新 generated code 链入同一二进制，5/5 通过，证明 FQN/Descriptor 无冲突。
  - 未将任何 v2 target 链入 Master、Worker 或 Plugin 生产目标，符合 add-only 边界。
  - Debug/Release 均构建成功，两套全量测试均为 53/53 通过。
- 下一步：提交 R02，进入 R03 Plugin v2 Provider Adapter。

### R03：Plugin v2 Provider Adapter
- **状态：** completed（`cc6ac2a`）
- 执行的操作：
  - 读取现有 `PluginRuntime`、ModelHost/PluginHost server 装配和旧 `RegistrationSession`，确认现有同步执行、并发准入与异常映射均集中在 Runtime。
  - 决定新增独立 v2 RPC Adapter，通过无 protobuf 的共享同步计算方法委托现有 Runtime；旧 v1 Service 保持原类和入口。
  - 决定新增窄 `PluginRegistrationClientV2`，只负责一次 Register/Heartbeat 且 `max_retry=0`；R04 再由会话层切换使用。
  - 先新增 Probe、v1/v2 共享执行、失败映射及 Register/Heartbeat 客户端测试，准备取得缺实现的 TDD red。
  - 新实现编译后，Adapter 4/4、旧 Runtime 29/29、新客户端 3/3 分别通过；Plugin 套件发现 brpc 会按短服务名拒绝同名 v1/v2 Service。
  - 将冲突的 v2 短名修正为 `PluginRuntimeV2Service` 与 `WorkerExecutionV2Service`，同步更新 V3 FQN 合同；这是同端口 Add→Switch 的必要条件。
  - `PluginRuntime::Calculate` 成为唯一同步准入/执行/校验 seam；v1 `CalculateExecution` 与 v2 Adapter 均委托它，旧异步链未改动。
  - ModelHost 与 PluginHost 在同一 brpc Server 同时注册 v1 Runtime 和 v2 Adapter；旧 Worker 注册链继续使用 v1。
  - 新 `PluginRegistrationClientV2` 提供一次 Register/Heartbeat 调用，传输失败与对端拒绝分离，Channel 禁用自动重试；尚未切入生产会话。
  - Adapter 4/4、Client 4/4、Plugin 14/14 通过；Debug/Release 均构建成功，两套全量测试均为 55/55。
- 下一步：提交 R03，进入 R04 Worker→Plugin 新控制面。

### R04：Worker→Plugin 新控制面
- **状态：** completed（`150cdbf`）
- 执行的操作：
  - 读取 V3 注册线性化、Probe、Heartbeat 与 endpoint owner 合同，并盘点现有 Directory/Client/Service/RPC/App 单线结构。
  - 确认现有 `PluginLeaseToken` 额外包含 lease deadline，需直接演进为仅含 endpoint + instance_id 的 `RuntimeToken`，避免保留等价 token。
  - 确认 R06 前 legacy Snapshot 仍消费旧 metadata，因此 R04 Plugin 进程需要临时双注册：旧注册保留 metadata，新注册/Heartbeat 激活 v2 控制面。
  - 先新增 replacement、owner 保留、stale heartbeat/remove 和超时延迟删除测试，准备取得 API 缺失的 TDD red。
  - Worker 内部描述统一为 `PluginInfo`，旧 `PluginKind` 仅保留公共 `PluginType` 类型别名；`PluginLeaseToken` 已删除并替换为 `RuntimeToken{endpoint,instance_id}`。
  - Directory 实现 Worker 生命周期 endpoint owner、同 key runtime 原子替换、条件 Touch/Remove/健康结果和旧元数据/v2 身份补全；升级 route 时会通知 Master 快照。
  - 新 `PluginRegistrationV2Rpc` 在一个全局注册串行器内完成请求校验、Probe、精确身份匹配和目录替换；WorkerApp 同端口注册 v1/v2 服务。
  - Plugin Process 会话初次双注册以保留 legacy Snapshot 元数据，之后只使用 v2 Heartbeat，不发送旧 Renew/Unregister。
  - Directory 5/5、注册竞态 4/4、真实 ModelHost 链 1/1 通过；C++ 已 clang-format，Debug/Release 构建及 57/57 全量测试全部通过。
- 下一步：进入 R05 Worker v2 Calculate Adapter。

### R05：Worker v2 Calculate Adapter
- **状态：** completed（`0acf23a`）
- 执行的操作：
  - 先新增 Worker v2 Provider、PluginClient v2 Calculate、业务拒绝映射、capacity gate 和传输失败条件淘汰测试，缺少 Adapter 时取得预期编译 red。
  - 新 `WorkerExecutionV2Rpc` 同端口暴露 `WorkerProbe/Calculate`；Probe 在注册前返回 instance/capacity，Calculate 仅做就绪门禁和协议映射，业务委托既有 `TaskService::Calculate`。
  - Worker→Plugin 同步 Calculate consumer 已切至 v2 `PluginRuntimeV2Service.Calculate`，请求只传 data，响应保留 success/data/message；Controller 固定 `max_retry=0`。
  - Worker 本地 capacity gate 保持唯一实现，v2 极端拒绝精确返回 `worker capacity exceeded`；旧 Start/Get 和异步链未改动。
  - Plugin Calculate 传输失败按 `RuntimeToken{endpoint,instance_id}` 条件移除 runtime，陈旧失败不能删除替代实例。
  - C++ 已 clang-format，Provider 3/3、PluginClient 10/10、TaskService 17/17、App 生命周期 14/14 聚焦测试通过。
  - Debug/Release 均构建成功，两套全量测试均为 58/58 通过。
- 下一步：进入 R06 Worker→Master 新控制面。

### R06：Worker→Master 新控制面
- **状态：** completed（`22c2a32`）
- 执行的操作：
  - 新增真实 `WorkerProbeClient` 与 Master v2 控制面 Adapter，注册过程在全局串行器内完成 Probe、instance/capacity 精确匹配和原子提交。
  - WorkerService 新增 v2 注册、精确 instance Heartbeat、完整 `ReportPlugins` 替换和逻辑 Plugin 聚合投影；v2 状态与 legacy Snapshot 投影隔离。
  - Worker MasterSession 初始注册及恢复切至 v2，并由单一控制面 bthread 串行 Heartbeat、dirty 全量 Plugin 报告和迁移期 legacy Snapshot。
  - Plugin 报告按 PluginKey 去重，单 RPC 在途；失败保留 dirty 并退避重试，通知合并不重复上报，会话恢复强制重放当前集合。
  - 新增注册延迟/并发覆盖、Probe mismatch、陈旧 Heartbeat/Report、名称一致性、legacy 隔离、真实 Probe Client 和 Worker 上报状态机测试。
  - C++ 已 clang-format，`git diff --check` 通过；Debug/Release 构建成功，两套全量测试均为 59/59。
- 下一步：进入 R07 Master 原子预留与 v2 同步切换。

### R07：Master 原子预留与 v2 同步切换
- **状态：** completed（`a0d00c3`）
- 执行的操作：
  - 新增 `WorkerSlot`、move-only `WorkerReservation` 和 `WorkerReservationResult`，析构/移动赋值精确释放原 slot 的 atomic active。
  - `WorkerService::ReserveWorker` 只基于 v2 Heartbeat、完整 Plugin 报告与注册 capacity，在单一锁域内完成选择和 active++。
  - Worker 实例替换新建 slot，旧 Reservation 通过 shared ownership 独立存活；陈旧传输失败按 endpoint+instance 条件失效，不会删除 replacement。
  - 新增独立 `WorkerClient` 并把生产同步 Calculate 切至 v2 RPC，单次 Controller 固定 `max_retry=0`；旧 Start/Get 迁移链保持不变。
  - `JobService::Calculate` 收敛为对唯一 `Run` 的委托，Reservation 覆盖完整执行调用并由 RAII 在所有返回/异常路径释放。
  - 新增并发容量、NotFound/Unavailable、旧 slot、move assignment、单在途执行、陈旧失败和 v2 客户端映射/禁重试测试；HTTP 测试 Worker 改为真实 v2 控制面 + legacy Snapshot 双报。
  - 首轮全量测试发现三个 HTTP fixture 只上报 legacy Snapshot，按迁移合同补齐 v2 Probe/Register/ReportPlugins 后转绿，未添加产品 legacy 回退。
  - C++ 已 clang-format，`git diff --check` 通过；Debug/Release 构建成功，两套全量测试均为 60/60。
- 下一步：进入 R08 Master Async JobExecutor 切换。

### R08：Master Async JobExecutor 切换
- **状态：** completed（`7a302c6`）
- 执行的操作：
  - 新增固定线程数、有界队列的 `JobExecutor`；`TrySubmit` 在队列满或停止中立即拒绝，`Stop` 将未开始任务收敛为失败并等待运行中调用结束。
  - 异步 Submit 改为先创建无 Worker 绑定的 Pending 记录，再提交 `JobExecutor`；提交失败原子移除 Pending，受理后只执行一次 `JobService::Run → Worker.Calculate`。
  - 删除 `JobService` 的 `kIndeterminate` reconcile、StartTask 重试和 GetTask 刷新生产逻辑；同步与异步现共用唯一执行链。
  - 保留并复用 `JobRegistry` 终态 retention、单结果/总结果字节预算；新增异步 Pending→Running→Terminal 与队列拒绝回滚接口。
  - 新增线程生命周期、队列满、停止取消/等待、后台传输失败不重试、异常隔离和真实 HTTP 503 无 `job_id` 测试。
  - Master YAML 增加 `master.job_executor.worker_threads/queue_capacity`，参考文档和 Master 模块说明同步新异步语义。
  - C++ 已 clang-format，`git diff --check` 通过；Debug/Release 构建成功，两套全量测试均为 61/61。
- 下一步：提交 R08，进入 R09 删除旧执行协议与状态机。

### R09：删除旧执行协议与状态机
- **状态：** completed（`60f1f49`）
- 执行的操作：
  - 删除 Worker `StartTask/GetTask`、Plugin `StartExecution/GetExecution`、JobEvent、Handshake/HealthCheck、RenewLease/UnregisterPlugin 协议与实现。
  - 删除 `WorkerTaskClient`、`TaskRpc`、Worker/Plugin 旧状态存储及其专属测试和 CMake target。
  - Worker/Plugin 执行面只保留 v2 `Probe/Calculate`；Master async 只保留本地 `JobExecutor + JobRegistry`。
  - Master Worker 路由只保留 `ReserveWorker()`；删除 legacy `SelectWorker/RegisterWorker`、旧负载字段和 route 索引。
  - Plugin 存活语义统一为 v2 Heartbeat，旧 Lease 命名改为 heartbeat timeout；Plugin 进程配置改为 `heartbeat_interval_ms`。
  - 保留裁剪后的 legacy metadata Register 与 Snapshot 双报，仅供 R10 删除前的 `/algorithms`、`/models` 发现接口。
  - 修复 v2 注册与 legacy 元数据补全竞态：临时快照只投影已补全实例，不把中间态误判为永久合同错误。
  - C++ 已 clang-format，Shell 语法与 `git diff --check` 通过；Debug/Release 构建成功，两套全量测试均为 56/56。
  - Standalone 与 Distributed Release 包均构建成功。
- 下一步：提交 R09，进入 R10 HTTP 切 cpp-httplib。

### V3.5 修订版 golden 修正 + C09.1-01 启动
- **状态：** in_progress（C09.1-01）
- 修正 V3.5 修订版 golden：/plugins 空 subtype 省略，非空才输出；R10 手工构造同样省略；DoD 同步。
- 使用 cpp-coding-standards + planning-with-files-zh 两个 skill；任务计划按 V3.5 修订版重排为 R09.1（C09.1-01..06）→ R10-R12。
- C09.1-01 蓝图：proto 增 ListPlugins/删 ListAlgorithms/ListModels；CMake 依赖闭环；HttpGateway+WorkerService 切换；WorkerTypes 删 discovery 专用字段；单元测试与 E2E 更新。
- 下一步：修改 master_http.proto 与 CMake，随后 HttpGateway/WorkerService/WorkerTypes。

### C09.1-01 — DiscoveryContractCleanup 完成
- **状态：** complete
- 实现：master_http.proto 增 ListPlugins/删 ListAlgorithms/ListModels；CMake import/build-order/link 闭环（dcp_protocol_common_v2）；HttpGateway/WorkerService 切 ListPlugins；WorkerTypes 删 ModelDescriptor/AlgorithmAvailability/capabilities/modelInfoJson 投影；MasterApp 注释同步。
- 用户指出 IsValidPlugin 弱化问题：model_info_json 校验保留在 WorkerReportRpc 协议边界（拒绝无效模型信息语境不变），PluginView 不再携带该字段，并补 RejectsSnapshotWithInvalidModelInfoJson 回归测试。
- 测试：MasterHttpServiceTest 增 ListPlugins_Empty/Get/跨Worker去重；WorkerServiceTest 增 ApplyPluginReport_NameConflictAcrossWorkersRejected；WorkerReportRpcTest 增无效 model_info_json 拒绝；E2E 切 /plugins 等待 + /algorithms、/models 不可达断言。
- 验证（均为真实执行）：Debug 构建通过；Debug 全量 56/56 PASS；Release 构建通过；Release 全量 56/56 PASS；http-e2e/standalone-e2e 真实进程通过。
- 经验：本沙箱默认禁止 socket bind（EPERM），网络/真实进程测试必须提权运行（sandbox_permissions=require_escalated）；未提权时 AllocateAvailablePort 失败导致集成测试 SKIP，不能当作通过。
- 下一步：C09.1-02 PluginRegistrationV2Authoritative（v2 注册权威化、session_id 七处改名、Plugin ticket、legacy feeder 收窄）。

---
*每个阶段完成后或遇到错误时更新此文件*
## 2026-08-17：C09.1-04 WorkerMasterV2Only

- 删除 legacy Snapshot 链：worker_control.proto、WorkerReportRpc、ApplySnapshot/GetAcceptedSnapshotRevision/ProjectLegacySnapshot、worker 侧 CaptureLegacySnapshot/CallLegacySnapshot。
- 删除 v1 Plugin 元数据链：plugin_registration.proto、PluginDescriptor 死字段、PluginInstance/RegisterPluginCommand 的 processId/protocolVersion、EnrichLegacyMetadata/MergeLegacyMetadataLocked、PluginRegistrationRpc、RegistrationSession legacy feeder。
- 心跳改名 snapshot_interval_ms→heartbeat_interval_ms（5s）；Master 侧 15s heartbeat_timeout_ms。
- PluginDirectory 收敛为 identity-only 冲突/幂等/合并逻辑。

## 2026-08-17：C09.1-05 CalculateAndLifecycleCleanup

- WorkerClient message 文本不再驱动机控制流（Controller OK + success=false = 计算失败，message 仅诊断）；删除 kCapacityExhausted。
- ReserveResult 固定为 std::variant<WorkerReservation, ReserveFailure>；选择与 active++ 同一临界区；reservation 析构只释放旧 slot。
- 最终 heartbeat 合同 5s/15s：PluginProcessConfig/RegistrationSession 5000ms，kDefaultPluginHeartbeatTimeoutMs=15000，PluginDirectory heartbeatTimeout 15000，config/dcp.yaml 与 e2e yaml 同步。
- 规范收口：同目录 include 去前缀、make_unique<brpc::Server>、kDefaultWorkerMaxConcurrency 复用、失实 Snapshot 注释修正。
- 测试：并发预留不超 capacity、旧 reservation 只释放旧 slot、Master 同端口重启 Worker 自动重注册、默认 5s/15s 断言。


### 2026-08-17：V3.5 Final Cleanup Patch（基于 8d86db1）
- **状态：** patch_ready，未执行编译/测试，等待用户本地验证。
- 修复 Master Worker 注册：由“持全局锁跨 Probe”改为 per-endpoint latest ticket；Probe 锁外执行，旧注册返回后 stale/no-op，不同 endpoint 可并发 Probe。
- R12 收口：删除 `IsMigrationCompatibleKey` 和空 subtype 升级逻辑，endpoint owner 与同 instance 幂等均要求完整 PluginKey 精确匹配。
- 按最新命名决策恢复 `instance_id/instanceId`：7 个 v2 Proto 字段及对应 C++/测试统一改回 instance 命名；语义仍是每次进程启动生成的 runtime fencing token。
- 清理 Master WorkerState 的 `registeredAt/reportedCapacity/usesV2Control`、`WorkerRegisterStatus`；TaskService 删除 `LoadSnapshot/sourceGeneration/WorkerExecutionFailureReason`，错误 message 只作诊断。
- 删除未调用 `MasterSession::permanentFailureCallback/PublishPermanentFailure`；`algorithmsChangedCallback` 改为 `pluginsChangedCallback`；修正 WorkerApp/README/architecture/reference 中 Snapshot/Lease/Unregister 等失实描述。
- `scripts/build.sh` 的 Conan install 改为 `tee` 实时输出并保留 `${BUILD_DIR}/conan-install.log`。
- 已做静态源码修改和测试用例更新；按用户要求本轮不执行编译与测试。
