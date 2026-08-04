# DCP V1.2.1 完整改改执行计划

## 目标

执行 `docs/DCP最新代码完整整改方案_080202.md`，依次完成 C00～C09，修复生产代码、测试、配置、部署和文档，并提交到当前分支。

## 方案编制阶段

| 阶段 | 状态 | 产出 |
|---|---|---|
| 1. 固化基线与审查结论 | complete | 当前 HEAD、门禁、构建测试及报告准确性结论 |
| 2. 建立问题—合同—代码—测试映射 | complete | 完整问题矩阵、优先级和依赖关系 |
| 3. 编写正式整改方案 | complete | `docs/DCP最新代码完整整改方案_080202.md` |
| 4. 自审与交付 | complete | 覆盖性检查、文件链接和交付摘要 |

## 整改执行阶段

| 阶段 | 状态 | 目标 |
|---|---|---|
| C00 | completed | 建立 V1.2.1 纠正包、新基线和版本化机器门禁 |
| C01 | completed | PluginRuntime 停止、Permit、容量和失败语义 |
| C02 | completed | Worker Plugin/Task 幂等、异常和停止语义 |
| C03 | completed | MasterSession 事件 flush 与停机闭环 |
| C04 | completed | 修复审查发现的 Job 对账、生命周期、状态映射、快照边界与验收缺口 |
| C05 | completed | RuntimeDb 单向运维投影、ready 生命周期及失败隔离已验收 |
| C06 | implementation-complete | V3 复审完成：App 生命周期、共享 Plugin 配置、固定 endpoint 与 Standalone 正式 localhost RPC 已收口；待用户环境双模式验收 |
| C07 | pending | plugin.db Schema v4、dcpctl 与部署 |
| C08 | pending | 文档、测试集合和工程收尾 |
| C09 | pending | 纯验收、稳定性、E2E、安装升级和发布 |

## 约束

- V1.2 文档是唯一整改依据，不以报告中的 V1.1 表述覆盖 V1.2。
- 正确性优先于架构收敛，架构收敛优先于文档和验收收尾。
- 每个实施阶段都必须包含测试、Debug/Release 构建、全量测试、Scope/Tree 门禁和中文原子提交。
- 不覆盖 `docs/remediation/v1.2/plan.md` 或伪造既有阶段验收记录。
- 测试 seam 固定为正式方案列出的公共接口/RPC/App/CLI，不测试私有实现。
- 每个行为按 red→green 小切片实现；阶段末按规范做双轴代码审查。

## 已知风险

- 当前 F12 Scope/Tree 失败，不能在原 F12 Start HEAD 上直接追加整改并继续声称 ACCEPTED。
- C00 必须先建立 V1.2.1 纠正执行包、新 Start HEAD、白名单和目录快照。
- 现有 Scope/Tree checker 固定 Fxx/v1.2，需版本化而不能覆盖历史证据。
- 当前有五个未跟踪文档/规划文件，均在 C00 明确归属；不得误收其他用户文件。

## 错误记录

| 错误 | 次数 | 处理 |
|---|---:|---|
| 无 | 0 | - |
| C06 方案写明先 Worker 后 Master，与 Worker 同步注册依赖冲突 | 1 | 实现按 Master 控制面先监听、Worker 再注册，整体失败逆序回滚 |
| C06 V2 将 PluginProcessConfig 伪装为 header-only 并遗漏真实构建依赖 | 1 | V3 恢复声明/实现分离，将实现编入既有 dcp_plugin_runtime，并补正 CMake 与阶段白名单 |
| C06 Standalone 测试仍按旧 RuntimeDb key/value Schema 查询 | 1 | 改为查询单例行 ready 列，消除两个假失败及 E2E 固定 5 秒空等 |
| C00 Tree 中文路径被 Git 引号编码 | 1 | 生成器的基线读取增加 `core.quotePath=false` 后重建快照 |
| C00 Release Master E2E 端口自碰撞 | 1 | PortUtils 进程内去重，重新构建并执行 Release 全量测试 |
| C00 Scope 暂存中文路径被转义 | 1 | 增加 staged Unicode 测试，Scope diff 禁用 quotePath |

## 交付结论

- 正式方案已生成并完成自审。
- 方案覆盖原报告全部 21 项问题、补充发现的 9 项关键问题和 C00～C09 全部纠正/验收阶段。
- Markdown 代码围栏成对，新增文件无尾随空格。
- 方案编制轮次只修改了文档和规划文件；当前轮次已获授权执行生产整改。
