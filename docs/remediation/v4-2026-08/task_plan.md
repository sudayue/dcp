# DCP 中优先级问题整改计划（审查报告 M/I/E/T 系列）

> 高优先级 H-1～H-7 已全部关闭（提交 dad36f4…91d3d23，见 progress.md）。
> 本计划承接审查报告剩余的中优先级问题，按域分六个阶段推进。
> 问题详情与代码位置见 findings.md。

## 目标声明

消除审查确认的约 23 项中优先级问题：运行层正确性缺陷（M-1/M-2/M-5）、热路径锁与扫描开销（M-3/M-4）、协议边界泄漏（M-7/I-7）、基础设施重复与死码（I-1～I-8）、工程卫生（E-1～E-4）、测试盲区（T-1～T-4）。每项独立小提交，全程保持全量测试绿色。

## 排序原则

1. 零风险工程卫生先行（建立 CI 保护，让后续整改被持续验证）；
2. 明确的行为缺陷其次（bug 性质，收益确定）；
3. 性能优化需先测量；
4. 结构性边界重构影响面最大，放在有 CI 保护之后；
5. 清理与补测试殿后。
每阶段内遵循最小连贯变更：一次只解决一个问题，附带针对性回归测试。

## 阶段总览

| 阶段 | 主题 | 任务 | 风险 | 状态 |
|------|------|------|------|------|
| P1 | CI 与工程卫生 | E-1、E-2、E-4 | 低 | complete（5217123） |
| P2 | 运行层正确性 | M-5、M-1、M-2 | 中 | complete（64aed2b） |
| P3 | 锁与热路径 | M-3 完成（fc385bc）；M-4 经评估维持现状（低频管理操作×微秒级开销，移出的三段式复杂度与 TOCTOU 风险不成比例） | 中 | complete |
| P4 | 协议边界收敛 | M-7、I-7 | 高 | pending |
| P5 | 基础设施清理 | I-2(8114878)、I-4(d3b538f)、I-5(3702f24)、I-6(72c48f1)、I-3(416d2c6)、I-1(664c865) 完成；I-8 评估后维持现状 | 中低 | complete |
| P6 | 测试补盲 | T-1、T-2、T-4、T-3 | 低 | pending |

## 阶段 P1：CI 与工程卫生（pending）

- [x] **E-1a** `.github/workflows/ci.yml` 触发分支扩展：push 分支加入 `2.2.*`（当前仅 main）
- [x] **E-1b** 修复 lint 步骤 `find src/ test/ -name "*.cpp" -o -name "*.h"` 缺括号问题（`-o` 优先级导致实际只检查 .h），应为 `\( -name "*.cpp" -o -name "*.h" \)`
- [x] **E-2** `.gitignore` 的 `/conan/` 整目录忽略改为精确排除（如 `/conan/build*/`、conan.lock 等 Conan 运行产物），避免 conan/profiles 与 recipes 下新增文件被静默忽略
- [x] **E-4** 固定 `/tmp/dcp_test_*.db` 的单测改用 pid 后缀临时路径（参照 MasterControlV2RpcTest.cpp:53 既有做法）：JobServiceTest.cpp:58、MasterHttpServiceTest.cpp 5 处
- [ ] **E-3（P1 编制时遗漏，待办）** test_http_e2e.sh:12-19 与 test_multi_worker_e2e.sh:16-22 硬编码固定端口 18710-18736 改为动态分配（对齐 test_standalone_e2e.sh:102-111 的 find_free_port 做法），消除并行 CI/端口残留 flaky
- **验收**：push 到 2.2.0 触发 CI；lint 对 .cpp 生效；全量测试绿（E-1b 经实测为审查假阳性，括号保留为防御性明确化）

## 阶段 P2：运行层正确性（pending）

- [x] **M-5** `SetAllowedEndpointHosts`（src/worker/Plugin/PluginRegistrationV2Rpc.cpp:195-198）数据竞争 API：最小修复 = 头注释明确"必须在 Start 前一次性配置"合同 + 断言/日志防运行时误用；备选（若需运行时可变）：mutex 保护
- [x] **M-1** 超时不再一刀切逐出 Worker：`WorkerClient::Calculate` 区分 `ETIMEDOUT`（brpc Controller.ErrorCode）与连接失败，超时映射新状态 `kTimeout`；`JobService::Run` 仅对连接级传输失败执行 InvalidateSession，超时仅记 WARN 并返回 503（连续超时由心跳失效自然摘除）
- [x] **M-2** `WorkerClient` 增加 `RemoveChannel(endpoint)`，`InvalidateSession` 成功逐出时联动清理（对齐 PluginClient 既有模式）
- **验收**：WorkerClientTest 新增超时/连接失败分支用例；JobServiceTest 新增"超时不逐出"用例；全量回归绿

## 阶段 P3：锁与热路径（pending）

- [x] **M-3** 移除 PluginService 六个公共入口的前置 `ExpireHeartbeats()` 全表扫描（PluginService.cpp:81-151），过期判定职责完全交给后台 1s 清扫例程；SelectInstance 内已有的心跳过滤保证不会选到死实例
- [x] **M-4（评估后维持现状）** `ApplyPluginReport`（WorkerService.cpp:153-163）跨 Worker O(W×P) 同名冲突检查移出调度临界区：方案 A=复制快照锁外比对；实施前先用现有测试锁定行为
- **验收**：plugin/master 套件全绿；如可行加一条吞吐微基准记录前后数据（findings.md 记录）

## 阶段 P4：协议边界收敛（pending，影响面最大）

- [ ] **M-7（暂缓，触发条件见下）** RPC 适配器与业务核心分离。关联项 **I-7 common include 收紧同样暂缓**（P4 收缩时遗漏记录，2026-08-24 补记）：CMake 目录级 include 无法按子目录限定传播，有效收紧需与 M-7 拆库同期进行（届时 core 公开头去 pb 后 proto 转 PRIVATE，common 各目标的 src/common 整目录暴露一并按消费关系重排）。两项合并为"协议边界结构性收敛"，触发条件一致：master/worker 各拆出 `dcp_master_rpc`/`dcp_worker_rpc` 独立 STATIC 目标（4 个 *V2Rpc/*.pb.h 使用者迁入），protobuf 链接改 PRIVATE；适配器头文件的 `.pb.h` include 经 pimpl 或前置声明消除
- [ ] **I-7** src/common 各目标（dcp_log/dcp_identity/dcp_net/dcp_config）的 `target_include_directories(PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})` 即暴露整个 src/common 的问题收紧：include 改为按目标的精确路径传播
- **验收**：业务核心目标（JobService/WorkerService/PluginDirectory 等）编译单元 grep 无 pb 类型；全库构建无警告；全量回归绿
- **注意**：本阶段触碰全部 CMake 目标图，单独成批提交，出问题可整体 revert

## 阶段 P5：基础设施清理（pending，逐项独立小提交）

- [ ] **I-2** PluginConstants.h 死常量删除（kMaxPlugin* 系列、kPluginError* 系列）；RPC 超时常量单点化（PluginClient.h:27-29 硬编码改引常量；RegistrationSession.cpp:21 重复定义去除）
- [ ] **I-4** HostExecutor.cpp:124-144 YAML 类型错误处理统一：全部字段显式报错（对齐 ModelExecutor readPositiveSize 模式）
- [ ] **I-5** ExecutionContext 字段可信化：多算法插件 algorithm 字段按请求路由（或文档化为"首个算法"并改名 firstAlgorithm）；requestId 从指针地址改为实例内递增 id
- [ ] **I-6** 死健康检查接口处置：删除 `IPlugin::IsHealthy`/`PluginExecutor::Healthy` 及 HostExecutor 实现（实际健康语义由心跳+Probe 承担），或接线到心跳周期——倾向删除（YAGNI，符合最小变更）
- [ ] **I-3** 结果大小限制双轨传通：PluginHostApp.cpp 组装 runtimeOptions 时把 executor 的 `MaxResultSizeMb()` 折算传入 maxResultBytes（取两者较小值），消除 64MB/32MB 两道独立生效
- [ ] **I-1** endpoint 校验双实现收敛：common Net/Endpoint 扩展支持 IPv6/DNS/CIDR（吸收 PluginRegistrationV2Rpc 匿名空间 150 行实现），Worker 侧改调公共实现
- [x] **I-8** 评估结论：维持现状。三套 CLI 各绑定行为合同（ModelHost gflags 支持 --input 一次性模式、PluginHost 手写解析承载 legacy 位置参数兼容期），统一需重写入口并同步 CLI 集成测试合同，风格收益不抵回归风险；待 legacy 兼容期结束后再评估
- **验收**：每项独立提交附测试；CLI 集成测试（verify 输出合同）全程绿

## 阶段 P6：测试补盲（pending）

- [ ] **T-1** LogConfig 单测：等级解析、非法等级告警回退、max_size/max_files 读取
- [ ] **T-2** StandaloneApp 白盒生命周期测试：启动顺序、IsWorkerRegistered 校验、失败逆序回滚（复用 failAfterMasterStart 注入钩子）
- [ ] **T-4** test/algorithm/bellhop/CMakeLists.txt 手工 add_test 改走 dcp_add_gtest 统一封装
- [ ] **T-3** worker integration 层：将散落在 plugins/master 套件的 Worker 真实注册链场景收编最小集合（评估后再定规模，避免形式化测试）
- **验收**：--suite worker 含 integration；元测试 test_run_tests_suites.py 通过

## 低优先级杂项清理结果（2026-08-24）

- 已修：E-3 端口动态分配（ecdc342）；文档注释七处（cbee3b7）；代码小修六处
  （/jobs/ 判重、Master RR 游标回收、MasterSession 启动守卫、cv 唤醒纪律、
  LogConfig int64、ParseLevel 告警）
- 评估后维持现状：ModelHostMain 早期 set_pattern（有意为之使 Init 前日志带格式，
  非冗余）；迁移链缺 001_to_002 首环（v1 schema 未存档不可复原）；proto 枚举映射
  双份维护（收敛需 pb 类型下沉 common，位置不当）；failAfterMasterStart 生产暴露
  （T-2 测试依赖）；StandaloneApp 轮询等待（AskToQuit 无句柄，开销可忽略）；
  resolver SQLite 样板重复（重构收益低）

## 第二轮全库审查：高优先级修复（2026-08-29 完成）

> 四路并行审查（Master / Worker / common+plugins+standalone / 构建+测试+CI）发现 55 项未留档问题，
> 编号 F-*（Master）/ W-*（Worker）/ N-*（基础设施）/ B-*（构建与 CI）。明细见 findings.md 同名小节。

### 已修复（均独立提交、附回归测试，Debug/Release 全量 55/55 PASS）

| 提交 | 内容 |
|------|------|
| 347aad7 | W-1 插件计算超时与传输失败分流，超时不再摘除健康实例（M-1 的 Worker→Plugin 方向同构漏网） |
| bac177c | W-2 MasterSession 失败路径退避失效导致重试风暴（WaitInterruptibly 谓词要求 !m_reportDirty，失败路径跳过全部退避等待，实测 400ms 重试 602 次） |
| 75404b4 | CI 补 conan profile detect（Conan 2 不自动建 default profile，新 runner 必失败）；E-1a 实际未落地（65b4b2f 仅改 find 括号），补 on.push.branches=[main,"[0-9]*"] |
| 89b1e83→05ad94d 前一批 | N-2 IPlugin 库路径包含性校验：ResolveContainedPath 提升为 plugins/Core/PackagePath 共享工具，HostExecutor 加载 library 前设防（此前仅 fs::exists，plugin.yaml 写 .. 可 dlopen 包外任意 .so） |
| 05ad94d | N-1 插件执行框架侧看门狗：PluginRuntimeOptions.executionTimeout（默认 120s），超时快速返回失败并放弃执行线程，abandonedCount 使 Stop 不被挂死插件永久阻塞；IPlugin 包声明的 default_timeout_ms 传通为框架看门狗 |
| 8911eee | F-1 RuntimeDb WAL 化 + busy_timeout 100ms→5s + BUSY/LOCKED 瞬态错误不再永久降级（原"一次写失败永久禁用"合同重写为恢复测试） |

### 遗留中优先级（待后续批次，均为评估/打包类）

- **F-2 / W-4** 调度热路径双侧同款 O(N) 全表扫描+排序持全局锁（WorkerService.cpp:182 ReserveWorker / PluginDirectory.cpp:150 SelectInstance）——建议先加性能测量再决定索引化
- **F-3** Job↔Worker 子模块类型层互相 include，执行端口契约拆中立头恢复单向依赖
- **F-4** bthread 周期清扫样板三处重复且 notify 纪律分叉，提取 PeriodicSweeper
- **F-5** 异步提交链路同一 payload JSON 解析 3 次（HttpGateway.cpp:254 / JobService.cpp:72,114）
- **W-3 / W-5 / W-6** MasterSession 生命周期三问题：Stop/Start 竞态窗口（:76-93）、bthread 启动失败守卫不释放永久报废（:76-81）、注册锁内同步执行业务回调隐式锁序（PluginRegistrationV2Rpc.cpp:103）
- **N-3** I-3 结果上限双轨在 ModelHost 侧残留（ModelExecutor 未暴露 MaxResultBytes）
- **N-4** ModelHost `--http` flag 名不副实（实际起 baidu_std 非 HTTP）
- **B 系列 CI**：依赖方向守卫脚本目标名失效且未接入 CI（check-target-dependencies.py:9）、CI 零缓存、测试无默认 TIMEOUT/job 无 timeout-minutes、brpc recipe 双轨、coverage job 与 build.sh 漂移、test_http_e2e.sh 端口覆盖语义破损等（见 findings.md）

### 遗留低优先级（顺手清理类）

F-8～F-14（JobExecutionPort 裸指针捕获顺序合同、SIGINT 文档失真、SQLite PUBLIC 链接、RuntimeDb 样板重复、未使用 include、HandleQueryJob 错误文案、RegisterWorker 不可达分支）；W-7～W-13（常量字面量重复、启动日志地址双拼端口、同目录 include 前缀、失真停机注释、PluginService 测试专用 API、注册身份校验双份、workerInstanceId 静默覆盖）；N-5～N-14（default_timeout_ms 校验遗漏、metadataDigest 死码、ToProtoType 双份、版本规范化三处重复、LogConfig include 顺序、IPlugin.h guard 位置、demo_interface.h pragma once、超限载荷先解析、Standalone SIGTERM 注册过晚、algorithms 空串漏检）；B-7～B-14（测试手抄源文件链接清单、可执行重复链接、PROTOBUF_IMPORT_DIRS 死变量、package.sh 死码、lint 版本不固定、e2e 脚本挂在 GTest_FOUND 下）。

## 明确不做（留档待议）

- 北向 HTTP bthread 化（见 docs/northbound-concurrency-evolution.md，触发条件未满足）
- 发布订阅/拉模式改造（用户已决策维持推模式）
- [x] git filter-repo 历史重写已完成（2026-08-24）：清除 docker 大包/third_party/.offline-env/cache/sources 三类历史路径（27 个 >1MiB blob 合计 1.24GiB，HEAD 均已不跟踪），.git 由 3.1GB 降至 152M；559→553 提交（6 个空提交剪除）；全新构建 + 55/55 测试验证。备份：~/dcp-pre-filter-backup-20260824.bundle（1021M，git bundle verify 校验完整）。
用户决策（2026-08-24）：当前不与远端同步，origin 保持移除状态。远端 URL 备忘：
https://github.com/sudayue/dcp.git；将来同步时 git remote add origin <URL> 后
force push --all 与 --tags
- 低优先级杂项（PROPOGATION 拼写、///\< 笔误等）：日常顺手清理，不占阶段

## 遇到的错误

| 错误 | 尝试次数 | 解决方案 |
|------|---------|---------|
| （H-7 期间）终态断言用小写 succeeded 失败 | 1 | 北向合同为大写 SUCCESS/FAILED，以 HttpGateway::InternalJobStateToString 为准 |
| （H-6 期间）块注释内 lib/*.so 触发 -Wcomment | 1 | 注释改写避开 /* 序列 |
| （H-6 期间）测试直接 include sqlite3.h 但 LIBS 移除了 SQLite | 1 | 直接使用 sqlite3 API 的目标必须保留链接 |
