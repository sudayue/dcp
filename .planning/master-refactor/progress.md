# DCP Master 模块重构进度

## 会话：2026-07-22

### 阶段 9：最终收尾整改
- **状态：** complete
- 最新审查确认主体重构及上一轮四项整改均正确，本轮仅处理 QueryJob 非法 JSON 响应体与旧路由文档。
- HTTP Gateway 是计划中已确认的公开 TDD seam；文档以 `kMasterRestfulMapping` 和当前源码为事实来源。
- Worker RPC 实例校验、SelectRoute 接口收敛、Job ID 冲突处理继续作为后续任务，不在本轮扩大范围。
- 首次 RED 使用真实 brpc GET 请求发送非法 body，但客户端未传输 GET body，代码进入查询分支并返回 404；测试改为直接调用 Gateway 的 HTTP Controller seam，以精确覆盖解析失败响应。
- QueryJob 非法 JSON 测试先确认 HTTP 400 但响应 attachment 为空；补写 Protobuf JSON 响应后 GREEN。
- 已按 `kMasterRestfulMapping`、MasterHttp.proto 和插件注册 Proto 清理 MasterApp.h、Master README、docs README/reference 的旧路由、错误码、字段和配置描述。
- Standards 复审推动测试使用完整有效依赖装配，并清理文档中的自动 json2pb、旧协议版本、无效 SDK 常量和重复 HTTP 细节；Spec 复审确认两项 P2 均完整落地且没有扩展到后续 P1/P3。
- Standards 与 Spec 最终复审均无剩余问题，clang-format dry-run 与 `git diff --check` 通过。
- Master HTTP 集成测试 10/10 通过；最终 Debug、Release 构建通过，32/32 全量测试通过，无新增源码编译警告。
- Release CMake 配置提示缓存中的 `CMAKE_TOOLCHAIN_FILE` 未被使用，未影响 Conan toolchain、编译或测试，评估为可接受的构建缓存提示。

### 阶段 8：审查报告问题修复
- **状态：** complete
- 用户要求修复 `docs/DCPMaster模块重构代码审查报告.md` 中发现的问题。
- 已核实 3 个 P0 与 1 个 P1 均在当前代码中成立；Worker RPC TOCTOU 按报告保留为后续协议任务。
- 以 JobManager、WorkerDirectory/WorkerControlGateway、JobRegistry 和 Standalone 公开接口作为已确认 TDD seam。
- 已完成四项修复及回归测试：路由失败 FAILED 记录、Standalone 无限 TTL、精确注销会话、FAILED 空错误主动刷新。
- TDD 与复审发现极端毫秒 TTL 转换为 `steady_clock` 纳秒精度时可能溢出；WorkerDirectory 已明确非正值语义，并在正值转换前判断时钟可表示上限。
- 定向测试通过；Debug 构建通过；全量 32/32 测试通过；Release 构建通过且无新增编译警告。
- Spec 与 Standards 两轴复审均通过；复审指出的 chrono 上下界问题已修复并补充边界测试。

### 阶段 0：基线与特征测试
- **状态：** complete
- 已读取 implement、planning-with-files-zh、tdd、code-review 和 C++ 工程规范。
- 已确认方案中的 WorkerExecutionPort、WorkerDirectory、JobRegistry、WorkerRouter、JobManager 及 Gateway 为测试 seam。
- 已保留上一个已完成计划，建立本次独立活动计划。
- 已盘点 Master/Standalone 源文件、类职责、测试目标与 CMake 装配基线。
- 用户显式指定全程使用 `cpp-coding-standards`，已加入强制实施与审查门禁。
- TDD 特征测试已补充：结果默认值、过期 route 返回 NOT_FOUND、过期 Worker 的重复/终态/新事件顺序，以及 Gateway 返回 Master 实际接受的快照 revision。
- TDD RED：旧快照请求 revision=1 时 Gateway 错误返回 1，实例不匹配 revision=9 时错误返回 9，而 Master 实际保留 revision=2。
- TDD GREEN：`WorkerDirectory::GetAcceptedSnapshotRevision` 在锁内返回当前 revision，Gateway 改为返回该值；WorkerDirectory 14/14、RouteJobCoordinator 12/12 通过。
- 阶段 0 完整 Debug 构建通过，27/27 全量测试通过，无新增编译警告。

### 阶段 1：Worker 执行类型与 WorkerClient
- **状态：** complete
- 准备先原样迁移命令/结果类型，再将 MasterApp 中三个 RPC Lambda 纵向迁移到 WorkerClient。
- TDD RED：新 `WorkerClientTest` 因 `Worker/WorkerClient.h` 尚不存在而编译失败。
- TDD GREEN：新增 WorkerExecutionPort、三个 Command、原样 Result 类型和 WorkerClient，MasterApp 中的 RPC 细节已迁出。
- WorkerClient 回环 brpc 测试在允许监听的环境中 3/3 通过，RouteJobCoordinator 回归 12/12 通过。
- 阶段 1 Debug 完整构建通过，28/28 全量测试通过，Master/Standalone 均已链接新类型和 WorkerClient。

### 阶段 2：WorkerDirectory 索引与会话类型
- **状态：** complete
- 准备通过 WorkerDirectory 公开 seam 先锁定首次/重复/实例替换返回值和快照自愈，再迁移目录并实现反向索引。
- TDD RED：新目标头 `Worker/WorkerDirectory.h` 尚不存在时编译失败。
- TDD GREEN：WorkerDirectory 已迁移到 Worker 目录，新增 WorkerSession/Hash/Set、WorkerRegisterResult 和 route 反向索引。
- 登记替换、快照自愈、route 变更、过期/满载区分、轮询、注销与快照 revision 定向测试 17/17 通过，旧协调器回归 12/12 通过。
- 阶段 2 Debug 完整构建通过，28/28 全量测试通过。

### 阶段 3：StandaloneWorkerExecution
- **状态：** complete
- 准备以 WorkerExecutionPort 为 seam 测试进程内 StartTask/CalculateTask 错误映射和 GetTask `fetched=false`，成功路径继续由 Standalone E2E 覆盖。
- TDD RED：`StandaloneWorkerExecution.h` 尚不存在时新测试编译失败。
- TDD GREEN：两个现有进程内 Lambda 已迁入 StandaloneWorkerExecution，GetTask 明确返回 `fetched=false + UNSPECIFIED`。
- 调整成员声明与显式 reset 顺序，保证 Adapter 不会比其引用的 WorkerComponent 长寿。
- 阶段 3 Debug 完整构建通过，29/29 全量测试通过。

### 阶段 4：JobRegistry
- **状态：** complete
- 准备在 JobRegistry 公开 seam 上按纵向 TDD 覆盖创建/查询、事件顺序、刷新、分发失败、批量 Worker 失效与终态保护。
- TDD RED：`Job/JobRegistry.h` 尚不存在时新测试编译失败。
- TDD GREEN：JobRecord、JobEventApplyResult、Job Map 和锁已迁入 JobRegistry，旧协调器改为委托 Registry。
- 事件顺序、绑定、状态/progress/revision、刷新、分发失败和 O(J+S) 批量 Worker 失效定向测试 9/9 通过，旧协调器回归 12/12 通过。
- 阶段 4 Debug 完整构建通过，30/30 全量测试通过。

### 阶段 5：WorkerRouter 与 JobManager
- **状态：** complete
- 准备分别以 WorkerRouter 和 JobManager 公开接口为 TDD seam，锁定路由错误码、固定 Worker 不重选、先建记录后分发、失败不重试、查询刷新和扫描生命周期。
- TDD RED：新目标分别因缺少 `Worker/WorkerRouter.h` 和 `Job/JobManager.h` 编译失败。
- TDD GREEN：WorkerRouter 固化选择/调用边界，JobManager 实现先记录后分发、无重试固定绑定、按需刷新和可停止扫描线程。
- WorkerRouter 3/3、JobManager 6/6 定向测试通过；阶段 5 Debug 完整构建与 32/32 全量测试通过。

### 阶段 6：装配切换与旧模块删除
- **状态：** complete
- 准备将两个 Gateway、MasterApp 和 StandaloneApp 切换到 WorkerRouter/JobManager，并按依赖逆序收敛生命周期，随后删除 RouteJobCoordinator。
- MasterHttpGateway 已按同步/异步职责分别依赖 WorkerRouter 与 JobManager；WorkerControlGateway 通过 JobManager 处理事件、实例替换和注销。
- MasterApp 与 StandaloneApp 已按非拥有引用的逆依赖顺序装配和释放；Standalone 在 WorkerComponent::StopAll 返回后才解绑回调。
- RouteJobCoordinator 源码、引用和旧测试目标已删除，关键 Gateway 行为迁移到 WorkerControlGatewayTest，3/3 通过。
- 首次全量测试因固定端口 18711 被其他进程占用而失败；端口释放后重跑 32/32 通过，确认与实现无关。
- Debug、Release 构建通过；分布式与 Standalone Release 打包均成功；README、architecture.md、reference.md 已同步。

### 阶段 7：审查、收敛与提交
- **状态：** complete
- 准备以 `82384d5` 为固定基线执行 Standards/Spec 两轴审查，修复范围内发现后复跑门禁并提交。
- Standards 审查发现并修复：扫描停止丢通知窗口、远端 GetTask job_id 未核对、头文件直接依赖和超大扫描周期乘法溢出。
- Spec 审查发现并修复：Standalone 启动失败清理、测试脚本旧目标、四类验收测试缺口和架构文档同步/异步表述。
- 复审结论：Standards 与 Spec 均无剩余问题。
- 最终 Debug、Release 构建通过，32/32 全量测试通过，clang-format dry-run 与 diff check 通过。

## 测试结果

| 测试 | 输入 | 预期结果 | 实际结果 | 状态 |
|------|------|---------|---------|------|
| Debug 基线构建 | `./scripts/build.sh debug` | 构建成功且无新警告 | 构建成功，Ninja 无待构建目标 | passed |
| 基线全量测试 | `./scripts/run_tests.sh` | 全部通过 | 27/27 通过，8.15 秒 | passed |
| 快照 revision TDD RED | `dcp_master_route_job_coordinator_test` | 新回归测试先失败 | 旧/异实例请求分别错误返回 1/9 | expected-failure |
| 阶段 0 定向测试 | WorkerDirectory + RouteJobCoordinator | 特征与 Bug 修复通过 | 14/14 + 12/12 通过 | passed |
| 阶段 0 完整构建 | `./scripts/build.sh debug` | Master/Standalone 等全部通过 | 构建成功，无新增警告 | passed |
| 阶段 0 全量测试 | `./scripts/run_tests.sh` | 全部通过 | 27/27 通过，8.03 秒 | passed |
| WorkerClient TDD RED | `./scripts/build.sh debug` | 新接口缺失时编译失败 | 缺少 `Worker/WorkerClient.h` | expected-failure |
| WorkerClient 定向测试 | `dcp_master_worker_client_test` | Start/Calculate/Get 及失败语义通过 | 3/3 通过 | passed |
| 阶段 1 完整构建 | `./scripts/build.sh debug` | Master/Standalone 及新 Adapter 通过 | 构建成功，无新增警告 | passed |
| 阶段 1 全量测试 | `./scripts/run_tests.sh` | 全部通过 | 28/28 通过，8.02 秒 | passed |
| WorkerDirectory TDD RED | `./scripts/build.sh debug` | 新目录/接口尚未存在时失败 | 缺少 `Worker/WorkerDirectory.h` | expected-failure |
| WorkerDirectory 定向测试 | `dcp_master_worker_directory_test` | 反向索引与会话语义通过 | 17/17 通过 | passed |
| 阶段 2 完整构建 | `./scripts/build.sh debug` | Master/Standalone 与新目录通过 | 构建成功，无新增警告 | passed |
| 阶段 2 全量测试 | `./scripts/run_tests.sh` | 全部通过 | 28/28 通过，8.08 秒 | passed |
| Standalone Adapter TDD RED | `./scripts/build.sh debug` | 新 Adapter 缺失时编译失败 | 缺少 `StandaloneWorkerExecution.h` | expected-failure |
| Standalone Adapter 定向测试 | `dcp_standalone_worker_execution_test` | 本地映射与 GetTask 语义通过 | 2/2 通过 | passed |
| 阶段 3 完整构建 | `./scripts/build.sh debug` | Master/Standalone 均通过 | 构建成功，无新增警告 | passed |
| 阶段 3 全量测试 | `./scripts/run_tests.sh` | 全部通过 | 29/29 通过，8.21 秒 | passed |
| JobRegistry TDD RED | `./scripts/build.sh debug` | 新并发模块缺失时编译失败 | 缺少 `Job/JobRegistry.h` | expected-failure |
| JobRegistry 定向测试 | `dcp_master_job_registry_test` | 状态与并发不变量通过 | 9/9 通过 | passed |
| 阶段 4 完整构建 | `./scripts/build.sh debug` | Master/Standalone 及 Registry 通过 | 构建成功，无新增警告 | passed |
| 阶段 4 全量测试 | `./scripts/run_tests.sh` | 全部通过 | 30/30 通过，8.04 秒 | passed |
| WorkerRouter/JobManager TDD RED | `./scripts/build.sh debug` | 新接口缺失时编译失败 | 分别缺少两个新头文件 | expected-failure |
| WorkerRouter 定向测试 | `dcp_master_worker_router_test` | 选择状态、固定绑定和输入校验通过 | 3/3 通过 | passed |
| JobManager 定向测试 | `dcp_master_job_manager_test` | 创建顺序、竞态、刷新、失效和生命周期通过 | 6/6 通过 | passed |
| 阶段 5 完整构建 | `./scripts/build.sh debug` | Master/Standalone 和新模块全部通过 | 构建成功，无新增警告 | passed |
| 阶段 5 全量测试 | `./scripts/run_tests.sh` | 全部通过 | 32/32 通过，8.27 秒 | passed |
| Gateway 定向测试 | `dcp_master_worker_control_gateway_test` | 事件、注销、快照 revision、实例替换通过 | 3/3 通过 | passed |
| 首次阶段 6 全量测试 | `./scripts/run_tests.sh` | 全部通过 | 固定端口 18711 被占用，首项失败 | infrastructure-failure |
| Master/HA/Standalone 定向回归 | 5 个 CTest 目标 | 生命周期切换无回归 | 5/5 通过 | passed |
| 阶段 6 全量测试重跑 | `./scripts/run_tests.sh` | 全部通过 | 32/32 通过，8.03 秒 | passed |
| Release 构建 | `./scripts/build.sh release` | 构建成功且无新增源码警告 | 构建成功 | passed |
| 分布式 Release 打包 | `package.sh distributed release` | 产物完整 | 打包成功 | passed |
| Standalone Release 打包 | `package.sh standalone release` | 产物完整 | 打包成功 | passed |
| 更新后 unit suite | `./scripts/run_tests.sh --suite unit` | 新增核心测试均被纳入 | 26/26 通过 | passed |
| 插件框架快速门禁 | `check-plugin-framework.sh --quick` | 新测试目标替代旧协调器目标 | 14/14 通过 | passed |
| 最终 Debug 构建 | `./scripts/build.sh debug` | 构建成功且无新增警告 | 构建成功 | passed |
| 最终 Release 构建 | `./scripts/build.sh release` | 构建成功且无新增警告 | 构建成功 | passed |
| 最终全量测试 | `./scripts/run_tests.sh` | 全部通过 | 32/32 通过，8.41 秒 | passed |

## 错误日志

| 时间戳 | 错误 | 尝试次数 | 解决方案 |
|--------|------|---------:|---------|
| 2026-07-22 | ReportWorkerSnapshot 回显请求 revision，与实际接受 revision 不一致 | 1 | 在 WorkerDirectory 中增加受锁保护的查询，Gateway 返回当前值 |
| 2026-07-22 | WorkerClient 回环测试在沙箱内无法监听 `127.0.0.1:0` | 1 | 在已授权的本地回环环境运行，3/3 通过 |
| 2026-07-22 | 首次小补丁因上下文中的重复行不存在而校验失败 | 1 | 重新读取实际文件，去掉错误 hunk 后成功应用 |
| 2026-07-22 | 直接 CTest 在受限沙箱中无法启动 Standalone 回环服务，60 秒超时 | 1 | 使用项目已授权的 `run_tests.sh` 复核，E2E 0.58 秒通过 |
| 2026-07-22 | 阶段 6 首次全量测试的固定端口 18711 被占用 | 1 | 中止后待端口释放重跑，32/32 通过 |
| 2026-07-22 | 格式化与 Release 构建串联后未命中 Conan 缓存写权限 | 1 | 单独运行标准 `./scripts/build.sh release`，构建成功 |

## 五问重启检查

| 问题 | 答案 |
|------|------|
| 我在哪里？ | 全部阶段完成 |
| 我要去哪里？ | 完成六个实施阶段、全量验证、审查和提交 |
| 目标是什么？ | 按方案拆分 Master 职责并删除 RouteJobCoordinator，保持现有语义 |
| 我学到了什么？ | 见 findings.md |
| 我做了什么？ | 完成基线、特征测试和快照 revision Bug 修复，正在提取 Worker 执行接口 |
