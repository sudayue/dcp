# 运维投影

`NodeProjection` 读取节点权威快照，单向对账到 `RuntimeDb`；投影失败不影响任务调度、节点登记或业务状态。

投影采用格式 8，默认路径为 `data/platform_runtime_v8.db`。操作定义只记录输入和输出编码
（`json` 或 `protobuf`），不保存载荷 schema。实例能力、操作启用状态和输入输出额度独立投影。

`Initialize` 先持有路径排他锁，再检查已有数据库的 `PRAGMA user_version` 与
`runtime_meta.projection_kind`。只有格式 7 配合 `dcp.platform.runtime.v7`、或格式 8 配合
`dcp.platform.runtime.v8` 的受管投影允许重建为格式 8；未知版本、缺失标记和版本标记混用均保留原文件。
锁持有至 `Close`，初始化失败仍保留已取得的锁。每次重建将就绪状态置为 0，由装配方明确设置就绪。

完整快照在同一 SQLite 事务中更新。缺失节点保留离线历史，插件与操作能力只保留在线快照。
瞬态写锁争用可重试，事务失败保留此前完整快照；外部工具以只读方式查询格式 8 与匹配的受管标记。
