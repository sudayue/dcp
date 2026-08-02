# DCP V1.2.1 纠正执行计划

> **基线 HEAD**：`346fd6c914f7055a0e8629d2cae52a14971cf15b`
>
> **基线 tree**：`ffb53693c63ae097cd3c2656bfc7fc18a0e3d524`
>
> **上位合同**：`docs/remediation/v1.2/design.md`、`interface-contract.md`、`plan.md`
>
> **完整方案**：`docs/DCP最新代码完整整改方案_080202.md`

## 执行阶段

| 阶段 | 目标 |
|---|---|
| C00 | 纠正包、基线和机器门禁 |
| C01 | PluginRuntime 正确性 |
| C02 | Worker Plugin/Task 正确性 |
| C03 | MasterSession 与停机事件闭环 |
| C04 | Master 类型、Job 一致性与正式调用链 |
| C05 | RuntimeDb 权威投影 |
| C06 | App、Config、Main、固定 endpoint 与 Standalone |
| C07 | plugin.db Schema v4、dcpctl 与部署 |
| C08 | 文档、测试集合与工程收尾 |
| C09 | 全量验收与发布 |

## 固定规则

1. 阶段严格串行，上一阶段 ACCEPTED 后才能开始下一阶段。
2. 每阶段从 progress 记录的 Start HEAD 比较全部提交和工作树变化。
3. 只允许 `file-allowlist.csv` 中的必做动作；漏做和越界均失败。
4. C00 后不修改两个 V1.2.1 checker、白名单规则或历史 V1.2 证据。
5. 每阶段完成专项测试、Debug/Release 构建、全量测试、Scope、Tree 和 `git diff --check`。
6. 实现提交与只修改 progress 的验收提交分离，Commit message 使用中文。
7. C09 禁止生产代码、测试逻辑和门禁修改；发现问题时标记 BLOCKED 并发布新的纠正包。
