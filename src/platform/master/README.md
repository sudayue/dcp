# src/platform/master — Master 服务

正式调用链：HTTP v2 → 有界 Job → Worker v3 Execute。Master 不链接 Worker 或算法实现。

| 组件 | 位置 | 职责 |
|---|---|---|
| MasterApp | App/ | 正式组件装配、启动回滚、关闭准入及逆序释放 |
| HttpGateway / HttpServer | Http/ | 元数据头校验、二进制输入、状态查询及下载适配 |
| JobTable | Job/ | 无锁纯标准库状态、期限索引和元数据名额 |
| JobRegistry | Job/ | 同步状态迁移、发布合同检查、结果存储协调 |
| JobExecutor / JobService | Job/ | 有界排队及派发，单次精确选择，不重试 |
| JobResultStore | Job/ | 接纳前预留、原子文件发布、物理额度及下载租约 |
| WorkerDirectory / WorkerService | Worker/ | Worker 实时会话、精确发布与独立容量配置 |
| WorkerClient / MasterControlRpc | Worker/ | v3 执行与控制协议适配 |
| RuntimeDb | Runtime/ | 单向本机运维投影，不参与执行路由 |

## HTTP

```text
GET  /api/dcp/v2/plugins
GET  /api/dcp/v2/plugins/{plugin_id}
POST /api/dcp/v2/plugins/{plugin_id}/jobs
GET  /api/dcp/v2/jobs/{job_id}
GET  /api/dcp/v2/jobs/{job_id}/result
GET  /api/dcp/v2/metrics
```

Job 提交固定版本、包摘要、操作和输入 schema；主体是业务原始字节。
状态只有有限元数据，成功结果通过文件读取租约下载，不做 Base64 或 JSON 包装。
成功保留期由部署显式配置并随接纳响应返回，额度不足时拒绝新请求，不提前淘汰有效结果。
详情见 [reference.md](../../../docs/reference.md)。

停止先关闭 Job 准入和 HTTP 监听，取消未派发任务；等待实际在途回调与结果写入完成，
再排空 HTTP 下载和控制服务，最后释放目录、Registry、存储及运维投影。
超时不能证明算法已经停止；Job 终态不再接受迟到回调。

旧 v2 RPC、数值身份和两类 Host 接口已移除；发布、操作和 schema 使用同一套 v3 内部合同。

Worker 报告以实例身份和源 report_sequence 双重防护；注册/报告/移除只更新内存目录并标记变化。WorkerService 的后台投影合并变化、失败重试和定期全量对账；连接可用和当前变化收敛为独立指标。组件析构自动停止所有后台任务，通知异常在边界隔离。

RuntimeDb 的 Worker 写入只通过 ReconcileWorkers 完整快照对账。目录变更返回变化标记或被移除会话，
不复制描述集合作为通知；后台获取权威快照，事务失败时重新获取最新状态重试。源报告过时检查在目录完成，
数据库不提供另一套事件序号写入接口；缺失会话的历史行保留为 OFFLINE，插件 profile 从当前快照重建。

HTTP 在 body 到达前校验提交头，所有有体方法共享读取预算，载荷移动进入 Job。/status 跟随正式组件 ready。结果保留不常驻 FD，下载首次读取时验证文件身份；磁盘操作不持 Job 表锁，Publishing 仍受原期限约束。准入通过发布索引的窄查询完成。
