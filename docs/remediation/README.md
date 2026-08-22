# DCP 2.1.1 整改归档

DCP 2.1.1 的架构与工程整改已经完成，C00～C09 全部关闭。

## 最终状态

- C08 生产整改提交：`159017ce28f6b1ecf78836b9bb32015c68a96c97`
- C08 阶段验收提交：`4d8e39f510e251b3db41fc14362a2a28e83a1e9a`
- C09 验收基线：`4d8e39f510e251b3db41fc14362a2a28e83a1e9a`
- Debug 与 Release 构建通过
- Debug 与 Release 全量测试在 C08 验收时均为 `51/51 PASS`
- Distributed 与 Standalone Release 发布包均生成成功
- 目标依赖方向检查通过
- C08 Scope `79/79 PASS`，Tree `457/457 PASS`

C09 只执行最终构建、测试、打包和文档收口，没有引入新的业务实现。

## 当前有效文档

- [系统架构](../architecture.md)
- [开发、配置、接口与部署参考](../reference.md)
- [DCP 2.1.1 发布说明](../release-notes-2.1.1.md)
- [部署合同](../../scripts/deploy/README.md)

整改过程中的问题矩阵、阶段白名单、目录快照、临时进度日志和专项设计方案已经从工作树清理。完整历史仍可通过 Git 提交记录追溯。

## V3 整改工件归档

V3（R00–R12）整改过程中的任务计划（task_plan.md）、进度日志（progress.md）与发现记录（findings.md）归档于 [v3/](v3/)。与上文政策一致：当前有效文档不包含过程性工件，过程历史集中于本归档目录与 Git 提交记录。
