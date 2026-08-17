# 任务计划：执行 DCP V3 整改方案

## 目标
按 `docs/DCP_协议HTTP执行链_整改设计与实施方案_V3_基于9c3500c.md` 的 R00～R12 顺序完成协议、身份、注册、执行链、HTTP、运维与发布整改，并让每个阶段可构建、可测试、可回滚。

## 当前阶段
R09.1 — C09.1-02（PluginRegistrationV2Authoritative），C09.1-01 已完成

## 各阶段

### R00：基线对账、合同冻结与依赖预置
- [x] 固化基线能力与 HTTP/async characterization
- [x] 引入并精确固定 cpp-httplib
- [x] 将依赖灌入默认离线 Conan 缓存
- [x] Debug/Release 构建与全量测试
- **状态：** completed（`b4e8f4d`）

### R01：PluginKey / Schema v5 / 部署键
- [x] 先写身份、Schema 迁移及部署键测试
- [x] 实现 PluginKey、Schema v5、迁移和部署链
- [x] 全量验证并提交
- **状态：** completed（`c15bd74`）

### R02：新 Proto target 只新增
- [x] 新增 v2 Proto 与生成目标
- [x] 验证新旧生成代码共存
- [x] 全量验证并提交
- **状态：** completed（`5f2f7aa`）

### R03：Plugin v2 Provider Adapter
- [x] 新增 Probe 与 Calculate Adapter 测试
- [x] 复用现有 Runtime/Executor 实现 v2 Provider
- [x] 全量验证并提交
- **状态：** completed（`cc6ac2a`）

### R04：Worker→Plugin 新控制面
- [x] 注册串行化、Probe、ABA/陈旧操作测试
- [x] 单线演进现有目录与 token
- [x] Debug/Release 全量验证
- **状态：** completed（`150cdbf`）

### R05：Worker v2 Calculate Adapter
- [x] 新 Provider/Client 映射与 capacity gate 测试
- [x] 复用现有 TaskService/PluginClient
- [x] Debug/Release 全量验证
- **状态：** completed（`0acf23a`）

### R06：Worker→Master 新控制面
- [x] Worker Probe/Heartbeat/ReportPlugins 测试
- [x] 实现新控制面与 legacy Snapshot 双报窗口
- [x] 全量验证并提交
- **状态：** completed（`22c2a32`）

### R07：Master 原子预留与 v2 同步切换
- [x] ReserveWorker 并发与旧 slot 生命周期测试
- [x] 实现 WorkerReservation 与 v2 sync seam
- [x] 全量验证并提交
- **状态：** completed（`a0d00c3`）

### R08：Master Async JobExecutor 切换
- [x] 有界队列、停止、失败语义测试
- [x] 实现单次 Calculate async 语义
- [x] Debug/Release 全量验证
- **状态：** completed（`7a302c6`）

### R09：删除旧执行协议与状态机
- [x] 扫描生产消费者
- [x] 删除旧 Start/Get、Execution/Task、JobEvent
- [x] 保留裁剪后的 legacy Snapshot 兼容面
- [x] 全量验证并提交
- **状态：** completed（`60f1f49`）

### R09.1：R09.1 收口（V3.5 修订版为正式设计执行合同）
按 `docs/DCP_R09.1整改与R10-R12设计执行方案_V3.5_修订版.md` 执行，不再使用旧 R10 混合计划。

#### C09.1-01 — DiscoveryContractCleanup
- [x] 文档 golden 修正：/plugins 空 subtype 省略 + subtype 输出规则
- [x] master_http.proto 增 ListPlugins，删除 ListAlgorithms/ListModels
- [x] CMake import/build-order/link 闭环（dcp_protocol_common_v2）
- [x] HttpGateway/WorkerService 切 ListPlugins；删 algorithms/models consumer
- [x] WorkerTypes 删 ModelDescriptor/AlgorithmAvailability/capabilities/modelInfoJson 投影
- [x] 测试：ListPlugins empty/取值/跨 Worker 去重；name conflict invariant；E2E /plugins + algorithms/models 不存在
- [x] Debug/Release 全量 PASS（56/56）+ clang-format + 提交
- **状态：** completed（提交后即下一阶段）

#### C09.1-02 — PluginRegistrationV2Authoritative
- [x] v2 Register 权威化、session_id 七处改名、Plugin ticket
- [x] legacy feeder 收窄为只写 legacy metadata，禁止改 identity/session/heartbeat/ticket
- **状态：** completed

#### C09.1-03 — RuntimeProjectionCutover
- [x] RuntimeDb user_version=3、worker_runtime 最终列、plugin_runtime 逻辑 schema
- [x] Worker OFFLINE 显式删 Plugin 行；dcpctl 同提交切 logical Plugin 投影；AVAILABLE 由行存在推导
- **状态：** completed

#### C09.1-04 — WorkerMasterV2Only
- [x] Worker registration ticket；删 legacy Snapshot 全链
- [x] snapshotInterval→heartbeatInterval 5s；snapshotTtl→heartbeatTimeout 15s；MasterConfig 三处+WorkerAppLifecycleTest
- [x] 删 legacy Plugin 元数据链（plugin_registration.proto/PluginDescriptor 死字段/EnrichLegacyMetadata/PluginRegistrationRpc/RegistrationSession feeder）
- **状态：** completed

#### C09.1-05 — CalculateAndLifecycleCleanup
- [x] 删 message 机器分支；ReserveResult 收口为 variant<WorkerReservation, ReserveFailure>
- [x] Plugin 心跳 10s→5s、timeout 30s→15s；Standalone 同步回归（默认 15s 断言、e2e yaml 5s）
- [x] 生命周期时序：并发容量、旧 slot 释放、Master 同端口重启 Worker 重注册、心跳重试重注册
- **状态：** completed

#### C09.1-06 — OfflineDependencyClosure
- [x] cpp-httplib 受控 bundle；verify.sh 删 source 数量硬编码，requires+test_requires 静态入口 + fresh --no-remote 全 graph 验收
- **状态：** completed（`ebf785e`）

### R10：HTTP 切 cpp-httplib（V3.5 修订版）
- [x] cpp-httplib 接管北向 HTTP，外部合同保持（含 /plugins golden 空 subtype 省略）
- [x] 删除 brpc HTTP 壳与 master_http.proto；legacy /jobs/calculate、/jobs/status 保留
- [x] 全量验证并提交
- **状态：** completed（`0e7e5c1`）

### R11：RuntimeDb / dcpctl / sqlite3 CLI
- [x] 新逻辑能力投影与 CLI 测试
- [x] 删除 Python sqlite3 状态路径
- [x] 全量验证并提交
- **状态：** completed（`fe23cdf`）

### R12：Feature Enable / Cleanup / 发布
- [x] 启用 subtype 与跨 PluginKey 重复 id
- [x] 完成部署、包、旧符号和双架构检查
- [x] Debug/Release/Standalone/Distributed 全量验证
- [x] 提交最终 feature enable
- **状态：** completed（`8d86db1`）

### V3.5 Final Cleanup（基于 `8d86db1`）
- [x] 代码修改：Master Worker registration ticket，Probe 锁外并发
- [x] 代码修改：删除 R12 后的 PluginKey 迁移兼容逻辑
- [x] 命名修订：runtime fencing 字段统一保留 `instance_id/instanceId`
- [x] 清理 Worker/Task 无消费者字段、重复结果状态、dead callback 和 algorithms 命名
- [x] 同步当前架构 README/AGENTS/progress/task_plan；build.sh Conan 输出改为实时日志
- [x] 补充/修订相关单元测试源码
- [ ] 用户本地 Debug/Release 构建与全量测试验证
- **状态：** patch_ready，等待本地验证

## 当前验证重点
1. Final Cleanup 后 Master 同 endpoint 旧注册不得覆盖新 `instance_id`，不同 endpoint Probe 应可并发。
2. R12 后 `PluginKey(type, subtype, id)` 必须精确匹配，空 subtype 不再作为迁移通配符。
3. runtime fencing 字段保留 `instance_id` 命名，只用于进程实例 ABA 防护，不进入 PluginKey、HTTP 或 RuntimeDb。

## 已做决策
| 决策 | 理由 |
|------|------|
| 严格按 R00→R12 施工 | 跨进程 seam 需要 Add→Switch→Delete |
| 每阶段独立测试和提交 | 保证可回滚、便于定位回归 |
| 不修改 V1/V2 未跟踪文档 | 它们属于用户现有工作，不在实施范围 |
| 复用既有同步链 | 避免重复实现现有 Calculate 业务能力 |

## 遇到的错误
| 错误 | 尝试次数 | 解决方案 |
|------|---------|---------|
| cpp-httplib Conan 下载被网络沙箱阻止（proxy 127.0.0.1:29290 `Operation not permitted`） | 1 | 已重新禁用 remote；下一次使用授权后的同一精确安装命令 |

## 备注
- 重大决策前重新读取本计划和 `findings.md`。
- 每阶段完成后更新状态与 `progress.md`。
- 外部资料只写入 `findings.md`，不写入本计划。
