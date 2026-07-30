# 历史方案权威索引（historical-plans.md）

> 生成阶段：§-1 文档权威清理 + P-1-02 历史方案登记
> 基线分支：`2.1.1` @ `a1972d6`
> 原则：代码和 Git 历史始终优先于旧文档中的“已完成”标记。

## 1. 架构文档权威谱系

当前 `docs/` 工作区仅保留最新架构对，中间版本已不在工作树（均为未提交的工作文件，已被 v3.1/v2.1 取代，无需物理归档）。

| 文档 | 状态 | 说明 |
|---|---|---|
| `docs/DCP完整架构设计方案_v3.1.md` | **ACTIVE** | 当前目标架构基线，上位文档 |
| `docs/DCP架构整改实施方案_v2.1.md` | **ACTIVE** | 当前实施计划，依据 v3.1 |
| v3.0 / v2.0 | SUPERSEDED | 已被 v3.1/v2.1 取代，不在工作树 |
| v2.1校正版 / v1.1校正版 | REFERENCE_ONLY | 中间校正稿，不在工作树 |
| v2 / v1（原始稿） | ARCHIVED | 首版，不在工作树 |

## 2. 历史专项方案登记

> 本节由 P-1-02 对账填充：`.planning/*` 10 个子目录 + `docs/` 下 4 份历史文档。
> 状态取值：ACTIVE / PARTIALLY_MERGED / SUPERSEDED / REVERTED / REFERENCE_ONLY。
> 状态以当前 `src/` 代码为准，不信任旧 `progress.md`。

### 2.1 `docs/` 下历史文档

| 文档 | 目标范围 | 关联提交/基线 | 状态 | 权威关系 |
|---|---|---|---|---|
| `Master模块重构执行方案.md` | Master 职责拆分，保持 HTTP/Proto/Worker 语义 | master-refactor（9 阶段 complete） | **SUPERSEDED** | 主体已落地，收尾归 v3.1 R10 |
| `DCPWorker模块重构整改方案.md` | Worker 整改基线（任务分发竞态、插件失效旁路、事件阻塞、终态无界） | HEAD `dcc41a7`（2026-07-26） | **PARTIALLY_MERGED** | 问题已识别，WorkerComponent 仍在；R04/R05/R06 待做 |
| `DCP_Model插件与插件数据库整体整改可执行计划.md` | Model 插件、plugin.db、运行态库、注册协议、发布链路 | 整改“已完成” | **SUPERSEDED** | Model 身份已落地（见 reconciliation §2），v3.1 取代 |
| `DCP_最新代码复核审查与整改报告_整改基线版.md` | 代码复核与整改基线 | HEAD `618aeb3` | **REFERENCE_ONLY** | 历史快照，不作为当前权威 |

### 2.2 `.planning/` 历史方案

| 目录 | 范围 | 状态 | 代码核实结论 |
|---|---|---|---|
| `master-refactor` | Master 模块重构 9 阶段 | **PARTIALLY_MERGED** | 6 个 Worker 组件 + Job + RouteJobCoordinator 删除已 DONE；Application/Scheduler/HttpGateway/Proto 收尾未做（R10） |
| `dcp_master_closure` | Master 整改收尾 | **PARTIALLY_MERGED** | 同上，收尾项仍存 |
| `master-deep-module-model-index` | ModelIndex 深化 | **PARTIALLY_MERGED** | `Application/Model/ModelIndex.h` 仍在，待收敛（R10） |
| `common-refactor` | Common 重构（P0/P1 + plugin_id/metadata_digest + 2.2 legacy 解耦 + 2.3 配置 + 2.4 ProtocolValidation） | **PARTIALLY_MERGED** | P0/P1 + plugin_id/metadata_digest DONE；2.2 LegacyRouteResolver **REVERTED**（被 `82384d5` 取代，`rg Legacy src` 无结果）；2.3 配置 **NOT_STARTED**（仅 PluginHostConfig/LogConfig 存在，记忆过时）；2.4 跳过 |
| `dcp-common-target-split` | Common target 拆分 | **PARTIALLY_MERGED** | dcp_log/protocol/config/protocol_validation 已建；identity/plugin_core 等未建（R02/R11） |
| `http-payload-migration` | HTTP 载荷迁移 | **PARTIALLY_MERGED** | 旧 envelope 经 `021d7d2`/`1eefcba` 恢复保留（C0：当前迭代保留兼容 + 建立下线门禁，非永久承诺，本轮不删除） |
| `plugin-framework-remediation` | 插件框架整改 | **PARTIALLY_MERGED** | SDK 存在；RuntimeService 未合并（R08）、ExecutionStore 未拆（R07） |
| `worker_module_implementation` | Worker 模块实施（依 DCPWorker方案） | **PARTIALLY_MERGED** | WorkerComponent 仍在、Task 未提取（R06）；问题识别未解决 |
| `worker_module_review` | Worker 模块审查 | **REFERENCE_ONLY** | 审查发现，非实施 |
| `build_failure` | 构建失败诊断（2026-07-28） | **REFERENCE_ONLY** | 事故记录，非架构 |
| `plugin-result-struct` | 插件结果结构 | **SUPERSEDED** | 无内容，已并入其他 |

### 2.3 关键回退/取代记录

- `70966f0`（抽离遗留 HTTP/plugin_id 兼容到独立模块）-> 被 `82384d5`（route_key 唯一身份，移除 plugin_id 兼容层）**取代**。`LegacyRouteResolver`/`LegacyHttpAdapter` 不在当前 src/。common-refactor 2.2 = REVERTED。
- 记忆所记“2.3 配置迁移已完成 4 个 Adapter”**与代码不符**，Config 实为 NOT_STARTED（R09）。
- `scheduler.proto` 不在仓库（NOT_PRESENT），v3.1 §14“仍可能存在”判定为不存在。

> 详细对账见 `reconciliation.md`，剪裁见 `scope-baseline.md`。

## 3. 权威清理动作（§-1）

- [x] 建立 `docs/refactor/` 目录与 `historical-plans.md` 索引
- [x] 给 `docs/` 下 4 份历史文档加 SUPERSEDED/PARTIALLY_MERGED/REFERENCE_ONLY 文件头标记（Master模块重构执行方案=SUPERSEDED、DCPWorker方案=PARTIALLY_MERGED、DCP_Model插件…=SUPERSEDED、最新代码复核报告=REFERENCE_ONLY）
- [x] 中间架构版本（v2/v2.1/v3.0/v2.0/v1/v1.1）已不在工作树，无需归档动作

禁止保留没有权威状态的多套可执行计划。
