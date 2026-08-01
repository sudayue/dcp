# DCP 整改执行包 V1.1 → V1.2 变化说明

V1.2 保留 V1.1 的目标模块和 F00–F12 总体顺序，修复执行前评审发现的基线、门禁与合同缺口。

| V1.1 | V1.2 |
|---|---|
| 以缺失的 `dcp.0801.tar.gz` 为唯一基线 | 以 Git commit `0c750a0` 与 tree `ddc4a5a` 为唯一基线 |
| 467 个 tracked files，基线清单含 8 个 `MISSING` | 448 个 tracked files，全部哈希直接从 Git blob 生成 |
| Scope 只比较工作树与当前 HEAD | Scope 比较阶段 Start HEAD 与当前工作树，覆盖已提交和未提交变化 |
| Scope 只拒绝越界变化 | 同时拒绝越界变化和未完成的必需动作 |
| F12 可修改验收 checker | checker 自 F00 起冻结，F12 不得修改 |
| F11 原位改名 Proto 字段但未开放调用方 | F11 同步开放发送端、接收端及其测试 |
| Start 超时直接将 Job 置为 FAILED | 超时归类为 `kIndeterminate`，同 WorkerSession、同 jobId 幂等重试和对账 |
| F07 固定接口提前要求 RuntimeDb | 明确 F07 与 F08+ 两个阶段接口合同及生效点 |
| 当前基线新增 `PluginRuntimeStore` 未被处理 | F04 将其状态并入 PluginDirectory 后删除源码和测试 |
| F00 也要求“上一阶段 ACCEPTED” | F00 明确豁免，F01–F12 才要求上一阶段 ACCEPTED |
| 发布只运行无参数 `package.sh` | 分别构建 distributed 与 standalone Release 包 |

V1.1 执行包不得继续用于 Agent 执行。
