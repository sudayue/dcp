# src/common — 公共模块

跨 Master / Worker / 插件协议共享的代码与生成物，输出静态库 **`dcp_common`**。

## 职责

- **Proto**：`proto/scheduler.proto`、`proto/plugin_runtime.proto` 等，在 [`CMakeLists.txt`](CMakeLists.txt) 中由 `protoc` 生成 `.pb.cc/.pb.h`。
- **模型与清理**：`model/`、`cleanup/` 等共享数据结构与服务端逻辑。
- **插件运行时**：`plugin/` 下 manifest 解析、插件进程拉起、`PluginRuntimeManager` 等与 Worker 协同。

## CMake

- 目标：`dcp_common`（`STATIC`）
- 依赖通过根 [`cmake/DcpDependencies.cmake`](../../cmake/DcpDependencies.cmake) 解析的 `protobuf`、`dcp::brpc`、`dcp::yaml_cpp` 等。

## 文档

- 架构总览：[docs/architecture.md](../../docs/architecture.md)
- 开发者指南：[docs/developer-guide.md](../../docs/developer-guide.md)
