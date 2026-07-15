# DCP 插件框架整改规划进度

## 会话：2026-07-15

### 阶段 5：R0 路由热修复

- **状态：** complete
- 已确认测试 Seam：`JobExecutor::Execute → WorkerService::ExecuteJob → PluginRuntimeService::Execute`。
- 已添加真实 brpc 分布式链路回归测试。
- Red 已确认：请求 `requested-plugin`，实际错误执行 catalog id 0 对应插件并返回 `catalog-zero-result`。
- 已在 Worker 线协议转换处显式设置 `id=-1`，相关测试 green。
- 已修复 Worker SQLite 测试数据库清理路径。
- Debug 完整构建通过；全量 22/22 测试通过，总耗时 247.08 秒。

### 阶段 6：R1 显式路由协议

- **状态：** complete
- `JobRequest`、`ExecuteJobRequest`、`PluginExecuteRequest` 已使用保持原字段号的 `oneof route_target`。
- Client→Master→Worker→Plugin 转换全部按 presence 分支处理，不再依赖 `id=-1`。
- 未知 catalog id 在创建作业前返回 `kNotFound`，冲突 catalog id 返回 `kConflict`。
- 已新增旧版线数据、字段号稳定、oneof 唯一性、缺失路由、catalog id 0、跨层透传测试。
- 已新增 `docs/plugin-route-protocol-compatibility.md`，记录滚动升级矩阵与兼容路径删除条件。
- Red/Green 已确认：缺失路由曾被空通道错误掩盖；未知和冲突 id 曾异步接受，现均同步拒绝。
- Debug 完整构建通过；全量 23/23 测试通过，总耗时 217.02 秒。

### 阶段 7：R2 插件实例身份与条件驱逐

- **状态：** complete
- 注册请求已增加 `instance_id`、`advertised_endpoint`、`metadata_digest`；响应返回 `generation`、`lease_token`、`lease_ttl_ms`。
- `PluginRegistry` 已升级为完整实例路由，精确幂等注册保留代次，实例或描述变化产生新代次。
- catalog id 冲突会拒绝且不改变现有索引；function/catalog 索引在替换时原子刷新。
- 执行失败、健康检查和注销均按 `instance_id + endpoint + generation + lease_token` 条件删除。
- Channel 缓存键已升级为 `endpoint + instance_id + generation`，不会跨实例复用旧连接。
- PluginHost、ModelManager 每次启动生成 UUID 实例 ID，并在成功注册后使用返回身份条件注销。
- 新增旧执行失败、旧健康检查失败、旧注销、同 endpoint 新实例、catalog 冲突和索引一致性测试。
- Debug 完整构建通过；全量 23/23 测试通过，总耗时 228.21 秒。

### 阶段 8：R3 租约、续租与重启收敛

- **状态：** complete
- 新增 `RenewModel` RPC，续租严格校验 `plugin_id + instance_id + generation + lease_token`。
- Worker 使用 `steady_clock` 管理租约，周期清理过期路由；精确重注册刷新租约，过期实例重注册产生新代次。
- 新增共享 `RegistrationSession` 深模块，ModelManager 与 PluginHost 统一使用受控 join 线程、抖动续租和可中断等待。
- Worker 重启或租约失效后会自动执行完整重注册；优雅关停执行条件注销，异常退出由租约过期收敛。
- 已确认 `src/plugins` 不再存在 detached thread，关停测试在 500ms 内完成。
- Debug 完整构建通过；全量 24/24 测试通过，总耗时 218.61 秒。

### 阶段 9：R4 Worker 快照与插件亲和调度

- **状态：** complete
- 新增 `worker_instance_id`、`master_epoch` 与 `ReportWorkerSnapshot` 完整快照协议。
- 新建 `WorkerPluginDirectory` 深模块，使用单调 revision 拒绝乱序/冲突快照，并按 45 秒快照 TTL 过滤实时可用 Worker。
- Master 维护 `plugin_id → Worker` 实时索引语义，catalog 冲突原子拒绝；算法和模型列表改由有效快照聚合。
- `DispatchChannelManager` 新增 endpoint 直连缓存，`RpcJobExecutor` 按 plugin id 选择节点并在快照失配时排除旧 endpoint 后有限换节点。
- Worker 每 10 秒及插件变化时上报完整内存租约快照；Master 重启后快照可隐式重建发现状态，无需重启 Worker/Plugin。
- 新增 100 次异构选择零错投、旧 revision、实例重启、快照过期、catalog 冲突、Master 重建和换节点测试。
- Debug 完整构建通过；全量 25/25 测试通过，总耗时 238.62 秒。

### 阶段 10：R5 元数据持久化与实时状态一致性

- **状态：** complete
- 新增 `PluginMetadataStore` RAII SQLite Adapter，Connection/Statement 生命周期和并发互斥从 `WorkerComponent` 中收拢。
- algorithms 改用 nlohmann/json 序列化；损坏 JSON 降级为空列表且不允许异常越过 Adapter 边界。
- 数据库路径已纳入 Worker/Standalone YAML 配置，数据库及注册回调在 brpc Server 监听前初始化。
- schema 使用 `PRAGMA user_version=1`，支持旧 schema 迁移并拒绝打开更高版本数据库。
- 实时模型列表以当前有效内存租约为基准；SQLite 历史行不会恢复可执行路由，元数据缺失也不会破坏执行面。
- 新增特殊字符 JSON、损坏 JSON、新旧 schema、不可写路径、并发读写和陈旧行隔离测试。
- Debug 完整构建通过；全量 26/26 测试通过，总耗时 248.67 秒。

### 阶段 11：R6 注册安全、身份验证与网络寻址

- **状态：** complete
- Handshake 已严格绑定协议版本、plugin/instance 身份、版本、算法集合和 metadata digest。
- `advertised_endpoint` 支持显式 IP/DNS，Worker 在反连前按回环、精确主机、IPv4 CIDR 或 DNS 后缀白名单校验。
- Plugin→Worker 注册/续租/注销使用 HMAC-SHA256、五分钟时间窗和一次性 nonce 防重放。
- Worker→Master 注册/注销/算法上报/完整快照使用同一控制面认证机制。
- ModelManager 支持显式 `--advertise`，插件服务以自身实例身份响应 Handshake。
- 新增 `docs/plugin-security.md`，记录生产密钥、mTLS sidecar、证书轮换和运维检查。
- Debug 完整构建通过；全量 26/26 测试通过，总耗时 228.75 秒。

### 阶段 12：R7 插件 ABI、并发、超时与资源隔离

- **状态：** complete
- 新增可安装的 `DcpModelApiV1` 纯 C 函数表，明确版本、结构尺寸、execute/free_result/health_check 契约。
- ModelLoader 在调用前验证完整函数表；未知、版本不兼容和缺少必需函数的 ABI 均拒绝加载。
- `string_ref`/`cstr` 保留一个迁移周期并输出弃用告警；文档明确 IPlugin C++ ABI 的工具链兼容矩阵。
- ZIP 模型和 IPlugin 宿主默认串行，显式配置最大并发和队列深度后才开放并发。
- 两类插件均限制请求载荷和结果大小，并封装执行/健康检查异常，防止异常越过 RPC 边界。
- 新增 `docs/model-abi-v1.md`，记录 ABI、内存所有权、迁移步骤及进程级超时边界。
- Debug 完整构建通过；全量 27/27 测试通过，总耗时 249.04 秒。

### 阶段 13：R8 可观测性、故障注入、迁移与文档收尾

- **状态：** complete
- 新增统一 `PluginMetrics`，覆盖注册/续租/Handshake、在线 Worker/插件/inflight、驱逐、快照、路由失配、调度重试、传输错误、超时、旧代次、catalog 冲突、队列、执行和元数据降级。
- 重写架构、源码模块、动态 API、开发和部署文档，删除已不存在的模块与 Worker 拉起插件等漂移描述。
- 新增故障矩阵、认证/ABI 滚动升级与删除条件，以及 `scripts/check-plugin-framework.sh` 快速/完整门禁。
- clang-format、脚本语法和文档漂移检查通过；x86_64 Debug/Release 构建通过。
- Debug 全量测试 28/28 通过，总耗时 259.06 秒。
- ASan/UBSan/TSan 与 aarch64 构建需要专用 CI/真机环境，未在当前 x86_64 会话中伪造验证结果。

### 阶段 1：现状审查

- **状态：** complete
- 已审查 Master→Worker→Plugin 路由、注册、Handshake、健康探测、SQLite 和动态库加载。
- 已确认 P0/P1/P2 问题及对应代码证据。
- 未修改产品代码。

### 阶段 2：构建与测试基线

- **状态：** complete
- `./scripts/build.sh debug` 构建通过。
- 沙箱内全量测试的 Worker 组件目标因回环监听权限失败。
- 按环境错误处理要求在沙箱外重跑，Worker 组件 8/8 通过。
- 其余 20 个测试目标通过。

### 阶段 3：完整整改方案设计

- **状态：** complete
- 定义稳定 `PluginDescriptor`、短生命周期 `PluginInstance`、`WorkerSnapshot`。
- 确定显式路由、实例代次、租约、全量快照、plugin-aware 调度、元数据分层和版本化纯 C ABI。
- 将实施拆分为 R0～R8，并记录依赖、测试、验收、迁移和回滚策略。

### 阶段 4：规划文件交付

- **状态：** complete
- 创建：
  - `.planning/plugin-framework-remediation/task_plan.md`
  - `.planning/plugin-framework-remediation/findings.md`
  - `.planning/plugin-framework-remediation/progress.md`
- 后续实施应从 R0 开始，先写失败测试。
- 已通过 `.planning/.active_plan` 将本规划设为当前活动规划，后续会话可自动恢复。
- 已在规划子目录运行技能完整性检查，退出码为 0。

## 测试结果

| 测试 | 输入 | 预期结果 | 实际结果 | 状态 |
|---|---|---|---|---|
| Debug 构建 | `./scripts/build.sh debug` | 编译成功、无新增警告 | 成功，Ninja 无需重编译 | 通过 |
| 全量测试 | `./scripts/run_tests.sh` | 21/21 目标通过 | 20 目标通过，1 目标受沙箱网络权限影响 | 环境受限 |
| Worker 组件复验 | `./scripts/run_tests.sh --regex dcp_worker_component_test`（沙箱外） | 8/8 用例通过 | 8/8 通过 | 通过 |
| R0 路由回归测试（red） | `./scripts/run_tests.sh --regex dcp_worker_distributed_plugin_routing_test` | 当前实现应错投 catalog id 0 | 按预期失败，返回 `catalog-zero-result` | Red 已确认 |
| R0 完整构建 | `./scripts/build.sh debug` | 构建成功 | 构建成功，无编译警告 | 通过 |
| R0 全量测试 | `./scripts/run_tests.sh`（沙箱外） | 22/22 目标通过 | 22/22 通过，247.08 秒 | 通过 |
| R1 缺失路由（red） | `RpcJobExecutorTest.ExecuteWithoutRouteTargetReturnsMissingParameter` | 当前实现先返回通道错误 | 返回 7001 而非 4005 | Red 已确认 |
| R1 未知 id（red） | `ResolvePluginIdTest.IdNotFoundIsRejectedSynchronously` | 当前实现错误接受 | 返回 RUNNING 并创建 job id | Red 已确认 |
| R1 catalog 冲突（red） | `ResolvePluginIdTest.ConflictingCatalogIdIsRejectedSynchronously` | 当前实现错误选择首项 | 返回 RUNNING 并路由到首个插件 | Red 已确认 |
| R1 完整构建 | `./scripts/build.sh debug` | 编译成功、无新增警告 | 成功 | 通过 |
| R1 全量测试 | `./scripts/run_tests.sh`（沙箱外） | 23/23 目标通过 | 23/23 通过，217.02 秒 | 通过 |
| R2 ABA 注册表（red） | `dcp_worker_plugin_registry_test` 编译 | 新身份接口尚不存在 | `PluginRegistrationClaim`、条件驱逐接口缺失 | Red 已确认 |
| R2 实例竞态 | `dcp_worker_component_test` | 旧执行/健康/注销不能删除新实例 | 12/12 通过 | 通过 |
| R2 完整构建 | `./scripts/build.sh debug` | 编译成功、无新增警告 | 成功 | 通过 |
| R2 全量测试 | `./scripts/run_tests.sh`（沙箱外） | 23/23 目标通过 | 23/23 通过，228.21 秒 | 通过 |
| R3 注册表租约 | `dcp_worker_plugin_registry_test` | 续租延后过期，旧身份不能续租 | 11/11 通过 | 通过 |
| R3 Worker 租约身份 | `dcp_worker_component_test` | 仅当前租约身份可续租 | 13/13 通过 | 通过 |
| R3 注册会话 | `dcp_plugin_registration_session_test` | 周期续租、快速停止、Worker 重启重注册 | 2/2 通过，161 毫秒 | 通过 |
| R3 完整构建 | `./scripts/build.sh debug` | 编译成功、无新增警告 | 成功 | 通过 |
| R3 全量测试 | `./scripts/run_tests.sh`（沙箱外） | 24/24 目标通过 | 24/24 通过，218.61 秒 | 通过 |
| R4 快照目录 | `dcp_master_worker_plugin_directory_test` | revision、实例、冲突、TTL、插件亲和选择正确 | 5/5 通过 | 通过 |
| R4 快照重建 | `dcp_master_service_test` 定向用例 | Master 可从快照重建并拒绝旧 revision | 2/2 通过 | 通过 |
| R4 异构换节点 | `dcp_worker_distributed_plugin_routing_test` | 路由失配排除旧 Worker 后成功 | 2/2 通过 | 通过 |
| R4 完整构建 | `./scripts/build.sh debug` | 编译成功、无新增警告 | 成功，61 个增量步骤 | 通过 |
| R4 全量测试 | `./scripts/run_tests.sh`（沙箱外） | 25/25 目标通过 | 25/25 通过，238.62 秒 | 通过 |
| R5 SQLite Adapter | `dcp_worker_plugin_metadata_store_test` | schema、JSON、不可写和并发行为正确 | 6/6 通过 | 通过 |
| R5 实时状态分层 | `dcp_worker_component_test` | 陈旧行不可执行，元数据缺失不移除实时路由 | 15/15 通过 | 通过 |
| R5 完整构建 | `./scripts/build.sh debug` | 编译成功、无新增警告 | 成功 | 通过 |
| R5 全量测试 | `./scripts/run_tests.sh`（沙箱外） | 26/26 目标通过 | 26/26 通过，248.67 秒 | 通过 |
| R6 Worker 注册安全 | `dcp_worker_component_test` | 身份不一致、非法端点、缺失/错误签名和重放均拒绝 | 18/18 通过 | 通过 |
| R6 Master 控制面鉴权 | `MasterControlPlaneAuthTest.*` | 未签名和重放 Worker 注册均拒绝 | 1/1 通过 | 通过 |
| R6 完整构建 | `./scripts/build.sh debug` | 编译成功、无新增警告 | 成功，63 个增量步骤 | 通过 |
| R6 全量测试 | `./scripts/run_tests.sh`（沙箱外） | 26/26 目标通过 | 26/26 通过，228.75 秒 | 通过 |
| R7 Model C ABI | `dcp_model_loader_test` | v1 加载、坏 ABI 拒绝、异常/限制/串行正确 | 15/15 通过 | 通过 |
| R7 IPlugin 隔离 | `dcp_plugin_host_service_test` | 异常、载荷/结果限制和默认串行正确 | 4/4 通过 | 通过 |
| R7 完整构建 | `./scripts/build.sh debug` | 编译成功、无新增警告 | 成功，Ninja 无需重编译 | 通过 |
| R7 全量测试 | `./scripts/run_tests.sh`（沙箱外） | 27/27 目标通过 | 27/27 通过，249.04 秒 | 通过 |

## 错误日志

| 时间 | 错误 | 尝试次数 | 解决方案 |
|---|---|---:|---|
| 2026-07-15 | Conan 缓存目录只读，构建无法更新时间戳 | 1 | 获批后在沙箱外运行构建，成功 |
| 2026-07-15 | brpc 测试无法在沙箱绑定 `127.0.0.1:0` | 1 | 沙箱外定向复验，成功 |
| 2026-07-15 | `check-complete.sh` 在仓库根目录报告未找到计划 | 1 | scoped plan 位于 `.planning/plugin-framework-remediation/`，改在该目录执行 |
| 2026-07-15 | `clang-format -lines` 不能在一次调用中处理多个文件 | 1 | 改为逐文件并行格式化，再单独构建 |
| 2026-07-15 | 直接运行 brpc 组件测试无法监听临时端口 | 1 | 确认为沙箱限制，沙箱外复验全部通过 |

## 后续实施检查点

1. 读取三份规划文件恢复上下文。
2. 将 R0 标记为实施中。
3. 先添加真实分布式失败测试，确认 `id=0` 覆盖问题。
4. 每完成一个 R 阶段更新本文件和 `task_plan.md`。
5. 每阶段执行格式化、构建和全量测试。

## 五问重启检查

| 问题 | 答案 |
|---|---|
| 我在哪里？ | R0～R8 已完成，本机交付验证通过 |
| 我要去哪里？ | 在专用 CI/真机补跑 sanitizer、长稳和 aarch64 发布门禁 |
| 目标是什么？ | 建立路由正确、重启收敛、无 ABA、plugin-aware、安全且 ABI 稳定的插件框架 |
| 我学到了什么？ | 见 `findings.md` |
| 我做了什么？ | 完成路由、收敛、持久化、安全、ABI/资源隔离、可观测性与文档门禁全部九个阶段 |

---

本文件持续记录 R0～R8 的实际实施进度。
