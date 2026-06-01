# proto — Protobuf 定义

DCP 项目所有 protobuf 消息和服务定义，由 `dcp_common` 统一编译，避免重复符号。

## Proto 文件

| 文件 | Package | 用途 |
|------|---------|------|
| `scheduler.proto` | `dcp.v1` | Master/Worker 共用消息、WorkerService 定义 |
| `MasterHttp.proto` | `dcp.v1` | MasterHttpService（北向 HTTP + 南向 RPC） |
| `plugin_runtime.proto` | `dcp.plugin.v1` | Worker ↔ Plugin Process 协议 |

## 关键约束

- 所有 Proto 在 `src/common/proto/` 由 `dcp_common` 统一编译
- 跨模块 proto 引用使用 `import "proto/<file>.proto"` 路径
- 算法结果类型定义在 `plugin_runtime.proto` 的 `AlgorithmResult` 中
