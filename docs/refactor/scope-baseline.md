# 范围基线与计划剪裁（scope-baseline.md）

> 阶段：P-1-08
> 依据：`reconciliation.md`（P-1-03~07 对账结果）
> 剪裁规则：DONE -> 只留回归验证；PARTIAL -> 只留差异；NOT_STARTED -> 保留完整任务；REVERTED -> 记录原因后按新设计做；NOT_PRESENT -> 不创建虚假任务。

---

## R 阶段剪裁总表

| R 阶段 | 原范围 | 剪裁后真实剩余 | 风险 |
|---|---|---|---|
| R01 物理结构差异迁移 | 目录+命名迁移 | 6 项（见下） | 低 |
| R02 Common/UUID | 删 Base/、引入 stduuid、Identity/ | 完整保留 | 低 |
| R03 Plugin 身份差异整改 | Model 补差 + Host 正式身份 + 删 -1 | Model 仅补结构差异；Host 完整；删 -1 | 中 |
| R04 Worker Plugin 子组件 | 拆 6 类为子目录组件 | 完整保留 | 中 |
| R05 PluginManager | 建统一入口 | 完整保留 | 中 |
| R06 Worker Task / 删 WorkerComponent | Task 模块 + Control 迁移 + 删 WorkerComponent | 完整保留（含 Runtime/Service 迁移） | 高 |
| R07 ExecutionScheduler + ExecutionStore | 拆线程/队列/状态 | 完整保留 | 高 |
| R08 RuntimeService 合并 | Model/Host Service 合并 | 完整保留 | 高 |
| R09 App/Config 差异整改 | 5 个 Config + 薄 Main | 4 个 Config 提取（PluginHostConfig 已 DONE） | 中 |
| R10 Master 收尾 | 收敛 Gateway/Job/Worker 边界 | 4 项收尾（已 DONE 的不重做） | 低 |
| R11 Namespace/CMake | 浅 namespace + alias | 完整保留（多数 alias 未建） | 中 |
| R12 发布/升级/核心验收 | 数据迁移+验收 | 完整保留 | 高 |

---

## 各阶段保留任务明细

### R01 物理结构差异迁移（6 项，纯迁移不改行为）
1. `src/plugins/ModelHost/` -> `src/plugins/Model/`（进程名 dcp_model_host 保留）
2. `src/plugins/Execution/` + `Registration/` + `PluginResultJson.*` -> `src/plugins/Core/{Execution,Registration}/`
3. `src/worker/PluginManager/` -> `src/worker/Plugin/`（类名暂不动，R04/R05 再拆）
4. `src/master/Proto/MasterHttp.proto` -> `src/master/Protocol/master_http.proto`
5. `MasterHttpGateway` -> `HttpGateway`（类名+文件名）
6. （核对）`master/Job/JobTypes.h` 是否独立，否则提取

> 不做：worker/Runtime->Control、worker/Service->Task 涉及类改名，归 R06。

### R02 Common/UUID（完整）
- 删 `src/common/Base/`
- 建 `src/common/Identity/Uuid.*` + `dcp_identity` target + `dcp::identity` alias
- 引入 Conan `stduuid`（第三方头只在 Uuid.cpp）
- 迁移 UUID 调用、增测试

### R03 Plugin 身份差异整改（差异实施）
- **R03-A Model**：身份语义已 DONE，**只补**内部结构差异（Package/Registry/Registration/Runtime/Sdk 按 v3.1 拆分，随 R01 目录迁移后进行）；已落地逻辑只加回归，不重写
- **R03-B Host**：完整（Schema `type∈{model,host}` + `UNIQUE(type,name,version)` + `PRAGMA user_version`；Host 种子数据；HostRegistry/HostIdentity；route=host/<plugin_id>）
- **R03-B04**：删 `WorkerDirectory.cpp:379`、`PluginRegService.cpp:97` 的 -1 分支（不增兼容）
- **R03-C/D**：PluginDescriptor 协议收敛 + 有界 Handshake（RegistrationOptions 唯一超时）

### R04 Worker Plugin 子组件拆分（完整）
从 `src/worker/PluginManager/` 6 个混合类拆为：
- `PluginRuntimeStore`（从 PluginMetadataStore）、`PluginDirectory`（从 PluginRegistry+PluginRuntimeDirectory）、`PluginChannelPool`、`PluginClient`、`PluginHealthMonitor`、`PluginSnapshotBuilder`、`PluginRegistrationValidator`、`PluginRegistrationService`（从 PluginRegService）
- 拒绝 capability 冲突（不依赖无序容器随机）

### R05 PluginManager（完整）
- 建最小接口（Start/Stop/RegistrationService/Execute/BuildSnapshot）
- 接管子组件所有权、启动/停止顺序、失败回滚、统一调用流程
- 替换 Worker 内部直接依赖

### R06 Worker Task / 删 WorkerComponent（完整，含迁移）
- `src/worker/Runtime/`（5 文件）-> `worker/Control/`，去 Worker 前缀：WorkerSchedulerClient->MasterControlClient、WorkerRegistrationRecovery->RegistrationRecovery、WorkerSnapshotState->SnapshotState、WorkerSnapshotReporter->SnapshotReporter、WorkerJobEventDispatcher->JobEventDispatcher
- `src/worker/Service/WorkerExecutionServiceImpl` -> `worker/Task/TaskService`
- `worker/Task/ExecutionCapacity` -> `TaskCapacity`
- 从 WorkerComponent 提取 `TaskExecutor`
- 删 `WorkerComponent.{h,cpp}`（827 行）+ 删空 `worker/Runtime/`、`worker/Service/`
- Host -1 删除可并入本阶段或 R03-B04（二选一，不重复）

### R07 ExecutionScheduler + ExecutionStore（完整）
- `src/plugins/Execution/ExecutionStore.*`（367 行，混线程/队列/状态/TTL）拆为 ExecutionScheduler + ExecutionStore
- 建 `ExecutionOptions.h`（kDefaultMaxConcurrency=4, kDefaultMaxQueueSize=12 唯一权威）
- AdmissionTicket reserve-then-commit；四类计数 reserved/queued/running/terminal
- 关闭方案 B；删 Model/Host 重复容量控制

### R08 RuntimeService 合并（完整）
- `src/plugins/ModelHost/ModelHostService` + Host 的 PluginHostService -> `plugins/Core/Runtime/RuntimeService`
- PluginExecutor 接口；ModelRuntime/HostRuntime 实现；ResultJson 提取
- 差异表 -> 参数化测试 -> 删旧 Service

### R09 App/Config 差异整改（4 项提取）
- 提取 MasterConfig、WorkerConfig、StandaloneConfig、ModelHostConfig（PluginHostConfig、LogConfig 已 DONE）
- 薄 Main；App 无 YAML 解析；配置可单测
- R09-B Execution 配置依赖 R07

### R10 Master 收尾（4 项）
1. `master/Scheduler/WorkerChannelPool.*` -> `master/Worker/`，删空 Scheduler/
2. 收敛 `Application/Model/ModelIndex.h` + `Application/Plugin/PluginAvailabilityView.h`（进 PluginCatalog 或 WorkerDirectory），删空 Application/
3. HttpGateway 改名（若 R01 未含）
4. Proto 路径规范化（若 R01 未含）
- **不重做**：WorkerClient/WorkerDirectory/WorkerExecutionPort/WorkerRouter/WorkerSession/WorkerSessionInvalidator/JobManager/JobRegistry（仅回归）

### R11 Namespace/CMake（完整）
- 浅 namespace 迁移（dcp::common/plugin/master/worker/standalone）
- 建 alias：`dcp::identity/plugin_core/model_runtime/host_runtime/master_core/worker_core/standalone_core`（当前仅 config/log/protocol/protocol_validation/plugin_sdk 已建）
- 收敛 plugin 三库（dcp_plugin_execution/result_json/registration）-> dcp_plugin_core
- 依赖检查、循环检测、PUBLIC/PRIVATE 审查

### R12 发布/升级/核心验收（完整）
- plugin.db 备份 + schema migration + Host 正数 ID + 幂等升级 + 整体回滚
- dcp-model-ctl 修复确定性（不依赖关联数组顺序、锁可靠）作为 self-managed 工具
- 性能门槛（延迟<=10%、吞吐<=10%、RSS<=15%）
- 核心验收清单（见 v2.1 §15.3）

---

## 剪裁后首批开工顺序（依 v2.1 §19）

```text
§-1 文档权威清理（进行中）
P-1 对账（本文件已完成）
C0 兼容合同冻结
P00 安全网（仅针对真实剩余工作）
R01 -> R02 -> R03 -> R04 -> R05 -> R06 -> R07 -> R08 -> R09 -> R10 -> R11 -> R12
Track S 可在 R05 后原型
```

**对账前不得直接启动**：R03/R06/R07/R08/Track S（依 v2.1 §19）。
现 P-1 已完成，下一步为 C0 + P00。
