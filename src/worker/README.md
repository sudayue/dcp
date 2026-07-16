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

插件注册、路由、元数据管理收敛在 `src/worker/plugin_manager/`（编入 `dcp_worker_core` 静态库）：

| 组件 | 路径 | 职责 |
|------|------|------|
| `PluginMetaStore` | `src/worker/plugin_manager/PluginMetaStore.h/cpp` | ZIP 插件元数据存储 |
| `PluginRegService` | `src/worker/plugin_manager/PluginRegService.h/cpp` | 接收插件 `RegisterModel` RPC |
| `PluginRegistry` | `src/worker/plugin_manager/PluginRegistry.h/cpp` | `pluginId → port` 路由表 |
| `PluginRuntime` | `src/worker/plugin_manager/PluginRuntime.h` | 抽象接口（header-only） |

这些组件与 `WorkerComponent` 同属 `dcp_worker_core`，直接编译链接。

## 依赖

- `dcp::protocol`：共享 Proto 桩
- `dcp::config`：Worker 配置结构
- `dcp::runtime_support`：共享模型、鉴权、指标与执行接口
- `dcp::log`、`dcp::plugin_sdk`：日志与插件 SDK 头
- 不依赖 `dcp_master_core`（仅跨模块集成测试例外）
- `plugin_manager/`（PluginRegistry/PluginRegService/PluginMetaStore/PluginZipExtractor）直接编入 `dcp_worker_core`，非外部依赖
