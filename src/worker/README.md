# src/worker — Worker 服务

接收 Master 的调度任务，管理本机插件进程并通过 brpc 调用插件算法，可执行文件 **`dcp_worker`**。

## 职责

- 扫描 `--plugin_dir` 下的插件包（含各 `plugin.yaml` 与 `bin/dcp_plugin_*`）。
- 拉起/健康检查插件进程，将任务转发至对应 `PluginRuntimeService`。

Worker **不直接链接**算法实现库；算法仅在独立插件进程中运行。

## 目录说明

- **`service/`**：`WorkerServiceImpl` 等。
- **`runtime/`**：与 Master 的调度客户端、任务执行链相关。
- **`WorkerMain.cpp` / `WorkerApp.cpp`**：入口与装配。

## 关键源文件

| 文件 | 职责 |
|------|------|
| `WorkerMain.cpp` | GFlags 与 `WorkerApp` 启动 |
| `WorkerApp.{h,cpp}` | 加载插件目录、`WorkerSchedulerClient`、注册 Master、启动 `WorkerServiceImpl` |
| `service/WorkerServiceImpl.{h,cpp}` | 实现 `WorkerService::ExecuteJob`，转调 `PluginRuntime::Execute` |
| `runtime/WorkerSchedulerClient.{h,cpp}` | 实现 `WorkerSchedulerApi`，向 Master 注册/注销 |

更完整的模块对照见 [docs/source-modules.md](../../docs/source-modules.md)。

## CMake

- `dcp_worker_core` + `dcp_worker`，见 [`CMakeLists.txt`](CMakeLists.txt)。

## 文档

- [docs/source-modules.md](../../docs/source-modules.md)
- [docs/architecture.md](../../docs/architecture.md)
- [docs/plugin-architecture.md](../../docs/plugin-architecture.md)
