# DCP 文档

`docs/` 按职责维护当前设计、接口、实现说明、验证和待办。

| 文档 | 阅读目的 |
|---|---|
| [README.md](README.md) | 文档导航、维护与历史追溯 |
| [architecture.md](architecture.md) | 当前架构、模块边界、身份、执行链与生命周期 |
| [design-and-implementation.md](design-and-implementation.md) | 按请求链路阅读设计原理、关键实现、资源寿命和测试入口 |
| [reference.md](reference.md) | 构建、配置、HTTP v4、插件接入、安装与运维 |
| [prepared-field-protocol.md](prepared-field-protocol.md) | 声学输入、CBOR 布局、单位及科学含义 |
| [verification.md](verification.md) | 验证入口、覆盖矩阵、验收摘要及未覆盖范围 |
| [readability.md](readability.md) | 代码可理解性与日常设计、审查标准 |
| [work-items.md](work-items.md) | 经核对的当前问题、候选改进与验收缺口 |

首次使用从仓库根 [README](../README.md) 开始；修改模块前阅读对应模块 README，
再按上表定位合同与验证要求。版本以 `VERSION` 为准，RPC 版本以 `cmake/DcpRpcVersion.cmake` 为准。

## 维护与追溯

设计与接口变化直接更新所属章节；验收只记录实际执行的范围、结果与限制。
尚未实施的建议集中在 `work-items.md`，完成后将有效规则归入对应文档并移除待办。
复杂任务的阶段和验收可写在对应待办条目、PR 或交付说明中。

历轮计划、审查报告、实施流水、旧发布说明与机器台账已退出当前文档树，原文保存在 Git 历史。
可用 `git log --all -- docs/` 定位历史版本，再用 `git show <提交>:docs/<历史路径>` 查看。
历史通过结果只适用于原记录的源码、环境和范围，不能代表后续工作区已通过验证。

仓库根 `AGENTS.md`、`README.md` 和各模块 README 继续维护协作规则、快速上手与局部职责。
