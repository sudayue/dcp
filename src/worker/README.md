# src/worker — Worker 服务

接收 Master 的调度任务，管理本机插件子进程并通过 brpc 调用插件算法，可执行文件 **`dcp_worker`**。

## 职责

- 启动时扫描 `./plugins/` 和 `./plugin_zips/` 下的插件包（含 `plugin.yaml` 或 `model_info.json`）。
- 通过 `posix_spawn` 拉起插件子进程，Handshake 验证后建立 `algorithm → PluginRuntime` 映射。
- 接收 Master 下发的 `ExecuteJob` RPC，将请求转发至对应插件子进程执行。
- 健康检查与自动重启：子进程异常退出时自动重新拉起并重试执行。

Worker **不直接链接**算法实现库；算法仅在独立插件进程中运行。

## 架构

```
WorkerApp
  ├── PluginRuntimeManager（插件生命周期管理）
  │     ├── DiscoverPluginManifests — 发现插件目录
  │     ├── PluginProcessLauncher — posix_spawn 拉起子进程
  │     ├── Handshake — 反向 RPC 验证插件可达
  │     ├── Execute — RPC 转发 + 故障自动重启重试
  │     └── Health Check — 进程存活检测 + 重启
  ├── WorkerSchedulerClient（与 Master 通信）
  │     ├── RegisterWorker — 向 Master 注册本 Worker
  │     └── UnregisterWorker — 向 Master 注销
  ├── WorkerServiceImpl（接收 Master RPC）
  │     ├── ExecuteJob — 接收作业并转调 PluginRuntime
  │     ├── LoadPlugin / UnloadPlugin — 动态插件管理
  │     └── ListPlugins — 查询已加载插件
  └── brpc::Server（RPC 服务）
```

## 启动流程

```
1. ExtractPluginZipsForStartup    — 解压 ./plugin_zips/*.zip 到 ./plugins/
2. PluginRuntimeManager::LoadFromDirectory("./plugins/")
   ├── 发现所有 plugin.yaml
   ├── 去重：同一算法名冲突时拒绝加载
   └── 对每个插件：posix_spawn → Handshake → 注册 algorithm→runtime 映射
3. WorkerSchedulerClient::RegisterWorker → Master
4. brpc::Server 启动，等待 ExecuteJob RPC
```

## 目录说明

- **顶层**：`WorkerApp`（生命周期管理）、`PluginRuntimeManager`（插件进程管理）、`PluginProcessLauncher`（进程拉起）
- **`service/`**：`WorkerServiceImpl` — 接收 Master 的 ExecuteJob / LoadPlugin / UnloadPlugin RPC
- **`runtime/`**：`WorkerSchedulerClient` — 向 Master 注册/注销，支持 HA 重试和熔断

## 关键源文件

| 文件 | 职责 |
|------|------|
| `WorkerMain.cpp` | 入口：解析 `--config` → 加载 AppConfig → 创建 WorkerApp |
| `WorkerApp.h/cpp` | 应用生命周期：组装 PluginRuntimeManager + SchedulerClient + RPC Server |
| `PluginRuntimeManager.h/cpp` | 核心：插件子进程发现、拉起、握手、执行路由、健康检查、故障重启 |
| `PluginProcessLauncher.h/cpp` | 底层：`posix_spawn` 启动子进程，管道通知端口，SIGTERM/SIGKILL 终止 |
| `service/WorkerServiceImpl.h/cpp` | RPC 服务实现：ExecuteJob 转发、LoadPlugin/UnloadPlugin 动态管理 |
| `runtime/WorkerSchedulerClient.h/cpp` | 向 Master 注册/注销，brpc Channel + Stub，HA 重试与熔断 |

## 插件子进程通信协议

Worker 与 PluginHost 子进程之间通过 brpc 通信：

```
Worker                                PluginHost (子进程)
  │                                       │
  ├─ posix_spawn ────────────────────────►│  启动，传入 listen_endpoint + notify_fd
  │                                       │
  │◄──────────── 管道通知 endpoint ───────┤  子进程报告实际监听地址
  │                                       │
  ├── Handshake RPC ────────────────────►│  验证插件可达性
  │◄──────────── plugin_id + algorithms ──┤
  │                                       │
  ├── Execute(payload_json) ────────────►│  作业执行
  │◄──────────── result ──────────────────┤
```

## CMake

- `dcp_worker_core`（静态库）+ `dcp_worker`（可执行文件）
- 依赖：`dcp_common`（公开），通过 brpc RPC 与 Master 通信
- 详见 [`CMakeLists.txt`](CMakeLists.txt)

## 文档

- [docs/source-modules.md](../../docs/source-modules.md)
- [docs/architecture.md](../../docs/architecture.md)
