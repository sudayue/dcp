# Worker 模块

Worker 是 DCP 的分布式执行节点，通过 brpc 与 Master 通信，
接收作业执行请求并转发给插件进程执行。

## 核心组件

| 组件 | 文件 | 职责 |
|------|------|------|
| `WorkerApp` | `WorkerApp.h/cpp` | 进程入口，组装组件、启动 RPC Server |
| `WorkerServiceImpl` | `service/WorkerServiceImpl.h/cpp` | 实现 `WorkerService`（接收 Master 的 `ExecuteJob` 等 RPC） |
| `WorkerComponent` | `WorkerComponent.h/cpp` | 核心编排层，装配插件管理组件并实现 `PluginRuntime` + `JobExecutor` |
| `WorkerSchedulerClient` | `runtime/WorkerSchedulerClient.h/cpp` | 向 Master 注册/心跳/上报算法列表的 RPC 客户端 |

## 插件管理组件

插件注册、路由、元数据管理已收敛到 `src/plugin/worker_runtime/`（`dcp_plugin_worker_runtime` 静态库）：

| 组件 | 路径 | 职责 |
|------|------|------|
| `PluginMetaStore` | `src/plugin/worker_runtime/PluginMetaStore.h/cpp` | ZIP 插件元数据存储 |
| `PluginRegService` | `src/plugin/worker_runtime/PluginRegService.h/cpp` | 接收插件 `RegisterModel` RPC |
| `ModelRegistry` | `src/plugin/worker_runtime/ModelRegistry.h/cpp` | `pluginId → port` 路由表 |
| `PluginRuntime` | `src/plugin/worker_runtime/PluginRuntime.h` | 抽象接口（header-only） |

`WorkerComponent` 通过 `dcp_worker_core` 的 PUBLIC 链接获得这些组件。

## 依赖

- `dcp_common`：Proto 桩 + 共享模型 + 网络工具
- `dcp_plugin_worker_runtime`：Worker 侧插件管理
- 不依赖 `dcp_master_core`（仅跨模块集成测试例外）
