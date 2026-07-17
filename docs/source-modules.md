# DCP 源码模块与调用链

## 构建目标

| 目录 | 目标 | 说明 |
|---|---|---|
| `src/common` | `dcp_protocol`、`dcp_config`、`dcp_runtime_support`、`dcp_log` | 跨进程 Proto、配置、安全签名、插件指标与日志 |
| `src/master` | `dcp_master_core` / `dcp_master` | 作业服务、Worker 插件目录、亲和调度 |
| `src/worker` | `dcp_worker_core` / `dcp_worker` | 注册、租约、路由、执行转发、元数据 |
| `src/standalone` | `dcp_standalone_core` / `dcp_standalone` | 组合 JobManager 与 WorkerComponent |
| `src/plugins/Registration` | `dcp_plugin_registration` | 插件注册、续租、重注册、条件注销会话 |
| `src/plugins/ModelManager` | `dcp_model_manager` | ZIP 模型加载与 RPC 宿主 |
| `src/plugins/Host` | `dcp_plugin_host` | IPlugin 动态库宿主 |

## 核心深模块

| 模块 | 路径 | 隐藏的复杂性 |
|---|---|---|
| ExecutionPort | `master/Application/Execution/ExecutionPort.h` | 隔离作业生命周期与本地/远程执行机制 |
| ModelIndex | `master/Application/Model/ModelIndex.h` | 仅索引 ModelManager 模型，完成 Model ID 解析与模型列表查询 |
| PluginAvailabilityView | `master/Application/Plugin/PluginAvailabilityView.h` | 聚合所有活动插件的算法可用性 |
| WorkerDirectory | `master/Scheduler/WorkerDirectory.*` | revision、实例替换、快照 TTL、Model ID 冲突、plugin-aware 选择，并实现两个查询接口 |
| WorkerChannelPool | `master/Scheduler/WorkerChannelPool.*` | endpoint 直连 Channel 缓存 |
| RemoteJobExecutor | `master/Scheduler/RemoteJobExecutor.*` | 路由目标透传、失配排除、有限换节点 |
| PluginRegistry | `worker/PluginManager/PluginRegistry.*` | 实例代次、租约、function/Model ID 索引、条件驱逐 |
| PluginRegService | `worker/PluginManager/PluginRegService.*` | HMAC、端点策略、反向 Handshake、持久化回调 |
| PluginMetadataStore | `worker/PluginManager/PluginMetadataStore.*` | SQLite RAII、schema 迁移、JSON、并发互斥 |
| WorkerComponent | `worker/WorkerComponent.*` | 路由解析、插件 Channel、执行、健康驱逐、实时/展示聚合 |
| RegistrationSession | `plugins/Registration/RegistrationSession.*` | 抖动续租、退避重注册、可中断关停 |
| ModelLoader | `plugins/ModelManager/Loader/ModelLoader.*` | ELF 检查、dlopen、ABI 验证、内存释放、资源限制 |
| PluginMetrics | `common/Observability/PluginMetrics.*` | `dcp_plugin_*` bvar 指标 |

## 作业调用链

```text
Client
  → MasterHttpGateway
  → JobManager::SubmitJob/Calculate
  → ModelIndex 将 Model ID 解析为 plugin_id
  → JobDispatcher
  → RemoteJobExecutor
  → WorkerDirectory::Select(plugin_id)
  → WorkerChannelPool::GetChannel(endpoint)
  → WorkerServiceImpl::ExecuteJob
  → WorkerComponent::Execute
  → PluginRegistry::FindRoute(plugin_id)
  → PluginRuntimeService::Execute
```

Standalone 通过 `WorkerComponentAdapter` 将本地 `WorkerComponent` 适配为三个 Master 应用接口；
JobManager 与 JobDispatcher 不包含部署模式分支，其余插件注册和执行语义不变。

## 状态来源

| 数据 | 单一事实源 |
|---|---|
| 插件当前可执行性 | Worker PluginRegistry 中未过期租约 |
| Master 调度拓扑 | WorkerDirectory 中未过期完整快照 |
| 插件展示描述 | PluginMetadataStore SQLite |
| 稳定插件身份 | plugin_id |
| ModelManager 外部路由标识 | Model ID（来自 PROPOGATION.json） |
| 短生命周期实例 | instance_id + generation + lease_token |

不要从 SQLite 或静态端点文件恢复路由；Master 调度只读取 WorkerDirectory。
