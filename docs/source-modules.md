# DCP 源码模块与调用链

## 构建目标

| 目录 | 目标 | 说明 |
|---|---|---|
| `src/common` | `dcp_protocol`、`dcp_config`、`dcp_log` 等 | 公共 Proto、无业务语义的 YAML 读取和日志 |
| `src/master` | `dcp_master_core` / `dcp_master` | HTTP Adapter、Worker 目录、作业投影与路由 |
| `src/worker` | `dcp_worker_core` / `dcp_worker` | 插件注册、租约、任务协调和执行转发 |
| `src/standalone` | `dcp_standalone_core` / `dcp_standalone` | 进程内组合 Master 路由核心与 WorkerComponent |
| `src/plugins/Registration` | `dcp_plugin_registration` | 注册、续租、重注册和条件注销会话 |
| `src/plugins/ModelManager` | `dcp_model_manager` | C ABI 模型加载和 Plugin Runtime 宿主 |
| `src/plugins/Host` | `dcp_plugin_host` | IPlugin 动态库宿主 |

## 核心模块

| 模块 | 路径 | 隐藏的复杂性 |
|---|---|---|
| RouteJobCoordinator | `master/Job/RouteJobCoordinator.*` | Worker 固定绑定、事件修订、终态投影和失联失败 |
| WorkerDirectory | `master/Scheduler/WorkerDirectory.*` | 实例替换、快照 revision/TTL、负载选择和旧 HTTP 路由转换 |
| WorkerChannelPool | `master/Scheduler/WorkerChannelPool.*` | Worker endpoint 直连 Channel 缓存 |
| PluginRegistry | `worker/PluginManager/PluginRegistry.*` | 多实例租约、route_key 索引和条件健康驱逐 |
| PluginRegService | `worker/PluginManager/PluginRegService.*` | 注册输入校验、端点策略、反向 Handshake 和续租 |
| TaskCoordinator | `worker/Task/TaskCoordinator.*` | 固定插件实例、Execution 轮询和单调事件 |
| WorkerComponent | `worker/WorkerComponent.*` | 注册服务、插件 Channel、同步计算、异步任务和健康探测 |
| RegistrationSession | `plugins/Registration/RegistrationSession.*` | 抖动续租、退避重注册和可中断关停 |
| ExecutionStore | `plugins/Execution/ExecutionStore.*` | Start 幂等、执行状态、并发上限和终态保留 |

## 新执行链

```text
Client
  → MasterHttpGateway：解析新 route_key 或转换旧 HTTP 路由
  → RouteJobCoordinator：选择并固定 Worker
  → WorkerChannelPool
  → WorkerExecutionService：StartTask / GetTask / CalculateTask
  → WorkerComponent + TaskCoordinator：选择并固定 Plugin 实例
  → PluginRuntimeService：StartExecution / GetExecution / CalculateExecution
```

Standalone 使用相同的 `MasterHttpGateway` 与 `RouteJobCoordinator`，通过进程内回调调用本地
`WorkerComponent`，不包含独立的旧执行 Adapter。

## 配置边界

`common/Config/YamlReader` 只负责加载 YAML、路径遍历和基础类型转换。具体字段、默认值和字段间校验分别位于
`MasterConfig.cpp`、`WorkerConfig.cpp`、`StandaloneConfig.cpp` 及插件进程自己的配置 Adapter；`App.cpp` 仅负责
组件装配和生命周期。

## 状态来源

| 数据 | 单一事实源 |
|---|---|
| 插件当前可执行性 | Worker PluginRegistry 中未过期租约 |
| Master 调度拓扑 | WorkerDirectory 中未过期完整快照 |
| 异步插件执行状态 | Plugin ExecutionStore |
| Worker 任务状态 | Worker TaskCoordinator |
| 外部 Job 状态 | Master RouteJobCoordinator 投影 |
| 旧 HTTP 展示描述 | PluginMetadataStore SQLite |
| 稳定插件身份 | `plugin_id` |
| 单次进程身份 | `instance_id` |

不要从 SQLite 或静态端点文件恢复路由。
