# 插件框架故障矩阵

本文将插件框架的主要故障模式、系统行为、观测信号和回归测试关联起来。发布前应结合
`scripts/check-plugin-framework.sh` 执行自动化门禁；生产告警阈值应按部署规模和流量基线配置。

| 故障场景 | 预期行为 | 主要观测信号 | 回归测试 |
|---|---|---|---|
| 注册密钥错误、时间戳过期或 nonce 重放 | 拒绝注册，不写入注册表 | `dcp_plugin_authentication_rejected_total` | `PluginRegistrationSessionTest.cpp` |
| 插件通告地址越权 | 拒绝注册，不发起 Handshake | `dcp_plugin_endpoint_rejected_total` | `PluginRegistrationSessionTest.cpp` |
| Handshake 身份或代次不一致 | 拒绝注册并关闭临时通道 | `dcp_plugin_handshake_rejected_total`、Handshake 延迟 | `PluginRegistrationSessionTest.cpp` |
| 同一实例旧代次迟到或断连 | 条件驱逐失败，保留新代次 | 注册拒绝/驱逐计数、存活实例数 | `PluginRegistryTest.cpp` |
| 插件停止续租 | 租约到期后条件驱逐并从快照消失 | `dcp_plugin_eviction_total`、`dcp_plugin_live_instances` | `WorkerComponentTest.cpp` |
| Worker 重启且插件继续运行 | 插件重试注册，目录最终恢复 | 注册成功/拒绝计数、存活实例数 | `DistributedPluginRoutingTest.cpp` |
| Master 收到旧版本快照 | 拒绝替换当前目录 | `dcp_plugin_snapshot_rejected_total` | `MasterServiceTest.cpp` |
| Master 收到合法新快照 | 原子替换 Worker 目录 | `dcp_plugin_snapshot_accepted_total` | `MasterServiceTest.cpp` |
| 目标实例不可达或执行失败 | 在亲和约束内重选；无候选时明确失败 | `dcp_plugin_transport_error_total`、`dcp_plugin_dispatch_retry_total` | `RemoteJobExecutorTest.cpp`、`DistributedPluginRoutingTest.cpp` |
| 插件并发或排队达到上限 | 快速返回资源耗尽，不无限堆积 | `dcp_plugin_execution_queue_rejected_total` | `PluginHostServiceTest.cpp` |
| 插件模型 ABI 不匹配 | 加载阶段拒绝，不调用未知 ABI | 启动错误日志 | `ModelLoaderTest.cpp` |
| 插件抛出 C++ 异常 | ABI 边界捕获并转为稳定错误 | `dcp_plugin_execution_error_total` | `ModelLoaderTest.cpp` |
| 元数据文件损坏或写入失败 | 保持实时注册能力并标记降级 | `dcp_plugin_metadata_degraded_total` | `PluginMetadataStoreTest.cpp` |

## 日志与指标约束

- 日志只记录 `worker_id`、`plugin_id`、`instance_id`、`generation`、快照版本和错误分类，不记录认证密钥与业务载荷。
- brpc `/vars` 暴露 `dcp_plugin_*` 指标；采集端应以计数器速率告警，避免把进程重启后的归零误判为恢复。
- 身份校验、端点校验和 Handshake 必须分别计数，便于区分攻击、配置错误和插件进程故障。
- 租约驱逐与快照拒绝出现持续增长时，应优先检查时钟偏差、网络抖动和滚动升级顺序。

## 人工演练

自动化测试通过后，预生产环境至少演练以下场景：终止插件进程、重启 Worker、重启 Master、注入错误密钥、
发送旧快照和压满插件执行队列。每项演练均应验证请求错误码、注册表收敛和上述指标变化一致。
