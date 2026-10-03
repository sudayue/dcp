# src/platform/standalone — 单机组合根

Standalone 组合正式 MasterApp 和 WorkerApp，内部仍走 localhost 控制/执行 RPC。
算法由独立插件进程运行，Worker 不加载或启动算法。

## 配置

Master 的 HTTP、Job、结果存储和容量配置从同一 `master` 段读取；成功保留期和结果目录必须显式提供。
`standalone` 段覆盖 HTTP/控制端口、Worker 端点与并发、运维投影路径。
直接构造 Options 时，也必须提供 `masterConfig.jobRegistry.resultRetention` 与 `masterConfig.resultStore.directory`。

## 生命周期

1. 启动 Master 控制与 HTTP 服务，ready 保持为 0。
2. 启动 Worker，通过正式 v3 控制面登记。
3. 确认登记后发布 ready；失败按依赖逆序回滚。
4. 停止先关闭 Master 准入和 HTTP 监听，再停止 Worker，最后排空并停止 Master。

Standalone 使用相同的 Job 终态、二进制下载、保留期限及执行不确定性语义。

Start/Stop 由显式生命周期状态及代号协调。旧组件和回调实际排空前保持停止中；并发 Stop 等待同一代完成，Start 在其后才创建新一代。失败启动回滚后可重试。
