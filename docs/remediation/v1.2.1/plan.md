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
| C08 | Plugin 失效与 Runtime 有界性、生命周期、构建测试和文档工程收尾 |
| C09 | 全量验收与发布 |

## C08 四个执行切片

> **正式 Start HEAD**：`99092ab3748507b1e0584af46e11ecf557ece484`
>
> **本次完整补丁直接应用基线**：`151a2bfdd3ba291229b3d4c4548f5d81a4fee6d5`

| 切片 | 范围 | 完成条件 |
|---|---|---|
| C08-01 | Plugin 租约失效、Channel 精确删除、PluginRuntime 共享准入和终态预算、Task 结果正文保留合同 | 移除事务副作用完整；同步/异步共享容量；终态按时间、数量和总字节有界；结果清理不破坏幂等 |
| C08-02 | Master/ModelHost/PluginHost/RegistrationSession 生命周期；固定 endpoint 公共解析；死状态清理 | 并发 Start/Stop 线性化、失败统一回滚、停止后可重启；配置解析单一来源 |
| C08-03 | target 级告警、目标架构、CTest 标签、动态 suite 与 XML | 不使用 `uname -m`；不全局关闭 Werror；每个测试唯一 module/layer 分类；XML 不重复执行 |
| C08-04 | Resolver/Main 边界、活跃文档和局部可维护性 | ModelHostMain 不掌握 Schema SQL；旧生产名仅允许出现在历史整改证据；不新增通用 Manager 框架 |

### C08 固定不变式

1. Plugin 租约到期必须与显式注销、健康驱逐使用同一移除副作用链，Directory 锁内只维护索引。
2. `maxRunning + maxQueued` 是同步和异步请求共享的接纳边界；PluginRuntime 不是永久结果仓库。
3. TaskService 只清理终态结果正文，`job_id`、请求指纹和首次启动结果保留到服务停止以维持幂等。
4. 生命周期收口使用各 App 内部最小状态机，不引入通用 LifecycleManager。
5. 生产配置的固定 endpoint 解析只有一个公共实现；注册 RPC 的 DNS/CIDR 安全策略保持独立。
6. CTest 目录是测试集合权威来源，不再维护测试目标名副本。
7. C08 允许修复复审确认的生产缺陷；C09 仍保持纯验收，禁止生产代码变化。

## 固定规则

1. 阶段严格串行，上一阶段 ACCEPTED 后才能开始下一阶段。
2. 每阶段从 progress 记录的 Start HEAD 比较全部提交和工作树变化。
3. 只允许 `file-allowlist.csv` 中的必做动作；漏做和越界均失败。
4. C00 后不修改两个 V1.2.1 checker、白名单规则或历史 V1.2 证据。
5. 每阶段完成专项测试、Debug/Release 构建、全量测试、Scope、Tree 和 `git diff --check`。
6. 实现提交与只修改 progress 的验收提交分离，Commit message 使用中文。
7. C09 禁止生产代码、测试逻辑和门禁修改；发现问题时标记 BLOCKED 并发布新的纠正包。
