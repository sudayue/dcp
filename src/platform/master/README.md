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
