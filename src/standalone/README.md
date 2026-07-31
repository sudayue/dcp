# standalone — 单机模式

Standalone 在一个进程内组合 Master 的 HTTP/路由核心、PluginManager 和 TaskExecutor；Plugin Process 仍独立启动并主动
注册、续租。

```text
StandaloneApp
  ├── HttpGateway
  ├── JobManager + JobRegistry
  ├── WorkerRouter
  ├── StandaloneWorkerExecution
  ├── WorkerDirectory（本地 Worker 快照）
  ├── PluginManager
  │   └── PluginRegistrationService / PluginDirectory / PluginClient / PluginHealthMonitor
  ├── TaskExecutor
  │   └── TaskCapacity / TaskCoordinator
  └── brpc::Server（HTTP、插件注册和执行共用端口）
```

分布式模式由 `WorkerClient` 通过 brpc 调用 Worker；Standalone 由 `StandaloneWorkerExecution` 进程内调用本地
`TaskExecutor`，后者借用同一组合根持有的 `PluginManager`。两种模式共享 HTTP、新旧路由转换、Worker 选择和 Job 投影视图。

Standalone 不扫描、解压或拉起插件。`dcp_model_host` 或 `dcp_plugin_host` 由部署系统启动后，向
Standalone 的 `PluginRegistrationService` 注册。

配置字段由 `StandaloneApp.cpp::LoadStandaloneProcessConfig` 读取和校验，`StandaloneApp` 同时负责组件装配与
生命周期。
