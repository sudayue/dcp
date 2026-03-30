# src/master — Master 服务

对外 HTTP API、作业生命周期与到 Worker 的 brpc 调度，可执行文件 **`dcp_master`**。

## 目录说明

- **`proto/`**：如 `MasterHttp.proto`，依赖 common 中 proto 的 import 路径。
- **`service/`**：`MasterServiceImpl` 等 HTTP 与业务入口。
- **`runtime/`**：`JobRuntime` 等与作业状态、HA 配置相关逻辑。
- **`MasterMain.cpp` / `MasterApp.cpp`**：进程入口与应用装配。

## CMake

- `dcp_master_core`（静态库）+ `dcp_master`（可执行文件）
- 详见 [`CMakeLists.txt`](CMakeLists.txt)。

## 文档

- [docs/architecture.md](../../docs/architecture.md)
- [docs/developer-guide.md](../../docs/developer-guide.md)
