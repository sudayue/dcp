# 插件框架故障矩阵

发布前结合 `scripts/check-plugin-framework.sh` 执行自动化门禁。

| 故障场景 | 预期行为 | 回归测试 |
|---|---|---|
| 注册字段或反向 Handshake 身份不一致 | 注册失败，不写入路由表 | `WorkerComponentTest.cpp` |
| 插件通告地址越权 | Handshake 前拒绝注册 | `WorkerComponentTest.cpp` |
| 插件停止主动续租 | 租约到期后驱逐并从 Worker 快照消失 | `PluginRegistryTest.cpp`、`WorkerComponentTest.cpp` |
| 旧健康探测结果晚于实例替换或续租 | 条件比较失败，不驱逐当前实例 | `PluginRegistryTest.cpp`、`WorkerComponentTest.cpp` |
| Worker 重启而插件仍运行 | 续租失败后执行完整重注册 | `RegistrationSessionTest.cpp` |
| Master 收到旧或重复快照 | 旧快照被拒绝，重复快照幂等 | `WorkerDirectoryTest.cpp` |
| Worker 满载或 route_key 不存在 | 分别返回资源耗尽或不存在 | `RouteJobCoordinatorTest.cpp` |
| Worker 失联或实例替换 | 绑定的未完成 Job 失败，不跨 Worker 重放 | `RouteJobCoordinatorTest.cpp` |
| 插件执行并发或队列达到上限 | 快速返回资源耗尽，不无限堆积 | `PluginHostServiceTest.cpp`、`ExecutionStoreTest.cpp` |
| 插件模型 ABI 不匹配或抛出异常 | 加载或 ABI 边界处转成稳定错误 | `ModelLoaderTest.cpp` |
| 展示元数据写入失败 | 实时租约和路由继续工作，元数据标记降级 | `PluginMetadataStoreTest.cpp` |

日志记录适用的 `job_id`、`route_key`、`plugin_id`、`instance_id`、`worker_instance_id`、快照 revision 和错误
分类，不记录完整业务载荷。租约驱逐与快照拒绝持续增长时，应检查进程重启、网络抖动和发布版本是否一致。
