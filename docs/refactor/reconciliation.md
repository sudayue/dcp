# P-1 对账结果（reconciliation.md）

> 阶段：P-1-03 ~ P-1-07
> 基线：`2.1.1` @ `a1972d6`，src 哈希 `e0da3779…`
> 原则：以当前 `src/` 代码为唯一证据，不信任旧 `progress.md` 的“已完成”标记。
> 状态：DONE=已存在且符合目标 / PARTIAL=存在但位置/命名/职责不符 / NOT_STARTED=不存在 / REVERTED=曾存在已被删 / NOT_PRESENT=目标项在本仓库不适用。
> 本文是起始基线快照，不随实施过程逐项改写；当前状态以 `docs/refactor/progress.md` 为准。

---

## 1. Master 模块（P-1-03，对应 R10）

| 目标 | v3.1 目标位置 | 当前代码证据 | 状态 | 差异/保留任务 |
|---|---|---|---|---|
| WorkerClient | master/Worker/WorkerClient.* | `src/master/Worker/WorkerClient.{h,cpp}` | DONE | 仅回归 |
| WorkerDirectory | master/Worker/WorkerDirectory.* | `src/master/Worker/WorkerDirectory.{h,cpp}` | DONE | 仅回归 |
| WorkerExecutionPort | master/Worker/WorkerExecutionPort.h | `src/master/Worker/WorkerExecutionPort.h` | DONE | 仅回归 |
| WorkerRouter | master/Worker/WorkerRouter.* | `src/master/Worker/WorkerRouter.{h,cpp}` | DONE | 仅回归 |
| WorkerSession | master/Worker/WorkerSession.h | `src/master/Worker/WorkerSession.h` | DONE | 仅回归 |
| WorkerSessionInvalidator | master/Worker/WorkerSessionInvalidator.* | `src/master/Worker/WorkerSessionInvalidator.{h,cpp}` | DONE | 仅回归 |
| JobManager / JobRegistry | master/Job/ | `src/master/Job/JobManager.*`、`JobRegistry.*` | DONE | 仅回归（核对 JobTypes.h 是否独立） |
| RouteJobCoordinator 删除 | （不存在） | `rg RouteJobCoordinator src` 无结果 | DONE | 已删除，仅回归 |
| WorkerChannelPool | master/Worker/ | `src/master/Scheduler/WorkerChannelPool.{h,cpp}`（位置不符） | PARTIAL | R10：移入 master/Worker/，删空 Scheduler/ |
| ModelIndex | （收敛进 PluginCatalog 或 WorkerDirectory） | `src/master/Application/Model/ModelIndex.h` 仍在 | PARTIAL | R10：收敛，删 Application/Model/ |
| PluginAvailabilityView | （同上收敛） | `src/master/Application/Plugin/PluginAvailabilityView.h` 仍在 | PARTIAL | R10：收敛，删 Application/Plugin/ |
| HttpGateway 命名 | master/Gateway/HttpGateway.* | `src/master/Gateway/MasterHttpGateway.{h,cpp}`（命名不符） | PARTIAL | R01/R10：改名为 HttpGateway |
| master_http.proto | master/Protocol/master_http.proto | `src/master/Proto/MasterHttp.proto`（路径+命名不符） | PARTIAL | R01：迁移为 Protocol/master_http.proto |
| WorkerControlGateway | master/Gateway/ | `src/master/Gateway/WorkerControlGateway.{h,cpp}` | DONE | 仅回归 |

**Master 小结**：6 个 Worker 组件 + Job + RouteJobCoordinator 删除均已 DONE。R10 真实剩余 = 4 项收尾（WorkerChannelPool 归位、Application 空层收敛、HttpGateway 改名、Proto 路径规范化）。原 P11 的“整理 WorkerClient/WorkerDirectory/WorkerRouter”等任务**全部剪裁为仅回归验证**。

---

## 2. Model 身份（P-1-04，对应 R03-A）

| 目标 | 当前代码证据 | 状态 | 差异/保留任务 |
|---|---|---|---|
| Model 目录 | `src/plugins/ModelHost/`（应为 Model/） | NOT_STARTED | R01：ModelHost/ -> Model/ |
| Model plugin_id > 0 | `RegistrationHelper.cpp:38` route=`model/<pluginId>`；`82384d5` route_key 唯一身份 | DONE | 仅回归 |
| route = model/<plugin_id> | `ModelHostService.cpp:60`、`RegistrationHelper.cpp:38` | DONE | 仅回归 |
| metadata_digest | `PluginRegistry.{h,cpp}`、`PluginRegService.cpp`、`ModelHostService.cpp` 均含；`5b746aa` | DONE | 仅回归 |
| ModelRegistry | `src/plugins/ModelHost/Registry/ModelRegistry.{h,cpp}` | DONE | 仅回归（随目录迁移） |
| Model 内部结构（Package/Registry/Registration/Runtime/Sdk） | 现为 ModelHostService+RegistrationHelper+Loader/ModelLoader+Registry，未按 v3.1 拆分 | PARTIAL | R03-A：补差异；R08：ModelHostService -> RuntimeService |

**Model 小结**：身份语义（plugin_id/route/metadata_digest/ModelRegistry）全部 DONE，**不重做**。真实剩余 = 目录迁移（R01）+ 内部结构按 v3.1 拆分（R03-A 差异）+ Service 合并（R08）。历史提交链 `5b746aa -> 82384d5 -> 035e071 -> bc4429b -> 141ad98` 已落地，仍在本分支。

> 关于 `70966f0`（抽离遗留 HTTP/plugin_id 兼容到独立模块）：其后 `82384d5`（route_key 唯一身份，移除 plugin_id 兼容层）将其取代。`rg Legacy src` 无结果。故 common-refactor 2.2 的 LegacyRouteResolver/LegacyHttpAdapter 工作 = **REVERTED/SUPERSEDED**，当前不存在双轨兼容。

---

## 3. Worker / Plugin（P-1-05，对应 R04/R05/R06）

| 目标 | v3.1 目标位置 | 当前代码证据 | 状态 | 差异/保留任务 |
|---|---|---|---|---|
| WorkerComponent 删除 | （不存在） | `src/worker/WorkerComponent.{h,cpp}` 827 行 | NOT_STARTED | R06：拆分后删除 |
| worker/Control/ 各组件 | worker/Control/ | 现在散落在 `src/worker/Runtime/`：WorkerSchedulerClient、WorkerRegistrationRecovery、WorkerSnapshotState、WorkerSnapshotReporter、WorkerJobEventDispatcher（命名带 Worker 前缀） | PARTIAL | R06：Runtime/ -> Control/，去 Worker 前缀（WorkerSchedulerClient->MasterControlClient 等） |
| MasterControlClient | worker/Control/ | `src/worker/Runtime/WorkerSchedulerClient.{h,cpp}`（用 `worker_control.pb.h`，非 scheduler） | PARTIAL | R06：改名迁移 |
| TaskService | worker/Task/ | `src/worker/Service/WorkerExecutionServiceImpl.{h,cpp}` | PARTIAL | R06：Service/ -> Task/，改名 TaskService |
| TaskExecutor | worker/Task/ | 不存在 | NOT_STARTED | R06：从 WorkerComponent 提取 |
| TaskCoordinator | worker/Task/ | `src/worker/Task/TaskCoordinator.{h,cpp}` | DONE | 仅回归 |
| TaskCapacity | worker/Task/ | `src/worker/Task/ExecutionCapacity.{h,cpp}`（命名不符） | PARTIAL | R06：ExecutionCapacity -> TaskCapacity |
| Plugin 子组件拆分 | worker/Plugin/{Registration,Directory,Client,Health,Store,Snapshot}/ | `src/worker/PluginManager/` 仍为混合类：PluginRegistry、PluginRuntimeDirectory、PluginChannelPool、PluginMetadataStore、PluginRegService、PluginKind | NOT_STARTED | R04：拆分为子目录组件 |
| PluginManager | worker/Plugin/PluginManager.* | 不存在 | NOT_STARTED | R05：建立统一入口 |
| worker/Execution/ | （v3.1 不假定存在） | `ls src/worker/Execution` 无此目录 | NOT_PRESENT | 不创建虚假删除任务（v3.1 §9.1 已明示） |
| Host plugin_id=-1 删除 | （不存在） | `WorkerDirectory.cpp:379`、`PluginRegService.cpp:97` 仍有 `plugin_id()==-1 && model_info().empty()` | NOT_STARTED | R03-B04：删除 -1 分支 |

**Worker/Plugin 小结**：R04（Plugin 子组件拆分）、R05（PluginManager）、R06（Task + 删 WorkerComponent + Control/Runtime 迁移）均为真实未做工作。`worker/Runtime/` 实为 Control 组件（迁移非删除），`worker/Service/` 实为 TaskService 来源——v3.1 的“去向由 P-1 确定”已落实。

---

## 4. Config（P-1-07，对应 R09）

| 目标 | 当前代码证据 | 状态 | 差异/保留任务 |
|---|---|---|---|
| LogConfig | `src/common/Log/LogConfig.{h,cpp}` | DONE | 仅回归 |
| PluginHostConfig | `src/plugins/Host/PluginHostConfig.{h,cpp}` | DONE | 仅回归 |
| MasterConfig | 不存在（配置内联在 MasterApp/Main） | NOT_STARTED | R09：提取 |
| WorkerConfig | 不存在 | NOT_STARTED | R09：提取 |
| StandaloneConfig | 不存在 | NOT_STARTED | R09：提取 |
| ModelHostConfig | 不存在 | NOT_STARTED | R09：提取 |

**Config 小结**：记忆所称“2.3 配置迁移已完成 4 个 Adapter”**与当前代码不符**（仅 PluginHostConfig + LogConfig 存在；近期 `1424f34 fix(config)`、`8bbd10e` 表明配置在回退调整）。R09 真实剩余 = 4 个 Config 提取（Master/Worker/Standalone/ModelHost）。

---

## 5. scheduler.proto 定性（P-1-06）

| 证据 | 结果 |
|---|---|
| `find . -name scheduler.proto` | 无文件 |
| `find build -name scheduler.pb.h` | 无生成 |
| 其他 .proto 是否 import | `rg "import.*scheduler" --glob '*.proto'` 无 |
| CMakeLists 是否引用 | `rg scheduler src --glob CMakeLists.txt` 无 |
| 残留“Scheduler”命名 | `src/worker/Runtime/WorkerSchedulerClient.h` 用 `worker_control.pb.h`（:33），非 scheduler；`kLegacySchedulerUnavailableCode`（:37）已标 Legacy |

**结论：NOT_PRESENT**。`scheduler.proto` 已从仓库移除，无需删除任务。残留仅为命名遗留（WorkerSchedulerClient 等），随 R06 Control 迁移改名时一并清理。v3.1 §14 的“仍可能存在”判定为：不存在。

---

## 6. 对账总体结论

- **已 DONE（剪裁为仅回归）**：Master 6 个 Worker 组件 + Job + RouteJobCoordinator 删除；Model 身份语义（plugin_id/route/metadata_digest/ModelRegistry）；LogConfig、PluginHostConfig。
- **PARTIAL（只留差异）**：Master 的 WorkerChannelPool 归位、Application 空层收敛、HttpGateway 改名、Proto 路径；Model 内部结构拆分；Worker 的 Control/Runtime 迁移、Service->TaskService、ExecutionCapacity->TaskCapacity；TaskCoordinator。
- **NOT_STARTED（保留完整任务）**：WorkerComponent 删除、TaskExecutor 提取、Plugin 子组件拆分（R04）、PluginManager（R05）、4 个 Config 提取（R09）、Host -1 删除（R03-B04）、ModelHost->Model 目录迁移（R01）。
- **REVERTED**：common-refactor 2.2 的 LegacyRouteResolver/LegacyHttpAdapter（被 `82384d5` 取代）。
- **NOT_PRESENT**：scheduler.proto、worker/Execution/。

R 阶段剪裁见 `scope-baseline.md`。
