# src/master — Master 服务

对外 HTTP API、作业生命周期与到 Worker 的 brpc 调度，可执行文件 **`dcp_master`**。

## 目录说明

- **`proto/`**：如 `MasterHttp.proto`，依赖 common 中 proto 的 import 路径。
- **`service/`**：`MasterServiceImpl` 等 HTTP 与业务入口。
- **`runtime/`**：`JobRuntime` 等与作业状态、HA 配置相关逻辑。
- **`MasterMain.cpp` / `MasterApp.cpp`**：进程入口与应用装配。

## 关键源文件

| 文件 | 职责 |
|------|------|
| `MasterMain.cpp` | GFlags 与 `MasterApp` 启动 |
| `MasterApp.{h,cpp}` | 注册 `MasterServiceImpl`、REST 路由、`brpc::Server` 生命周期 |
| `service/MasterServiceImpl.{h,cpp}` | HTTP/RPC 统一入口，作业提交与查询、Worker 通道、`ResultCleanup` |
| `runtime/JobRuntime.{h,cpp}` | 作业与 Worker 内存状态、`workers.list`、挑选 Worker 执行 |
| `proto/MasterHttp.proto` | `MasterHttpService`（import `common` 的 `scheduler.proto`） |

更完整的模块对照见 [docs/source-modules.md](../../docs/source-modules.md)。

## CMake

- `dcp_master_core`（静态库）+ `dcp_master`（可执行文件）
- 详见 [`CMakeLists.txt`](CMakeLists.txt)。

## 文档

- [docs/source-modules.md](../../docs/source-modules.md)
- [docs/architecture.md](../../docs/architecture.md)
- [docs/developer-guide.md](../../docs/developer-guide.md)
