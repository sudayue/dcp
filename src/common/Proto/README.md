# Proto — 跨模块 Protobuf 定义

本目录只保存 Master、Worker 与 Plugin Process 之间共享的协议，由 `dcp_protocol` 统一编译。
Master 独占的北向协议位于 `src/master/Proto/`，由 Master 模块独立生成。

## Proto 文件

| 文件 | Package | 用途 |
|------|---------|------|
| `scheduler.proto` | `dcp.v1` | Master → Worker 作业执行服务与共享插件消息 |
| `MasterWorkerControl.proto` | `dcp.v1` | Worker → Master 注册、注销和快照上报服务 |
| `plugin_runtime.proto` | `dcp.plugin.v1` | Worker ↔ Plugin Process 协议 |
| `plugin_registry.proto` | `dcp.plugin.v1` | Plugin Process → Worker 注册协议 |

## 关键约束

- 只有跨模块 Proto 放在 `src/common/Proto/` 并由 `dcp_protocol` 编译
- Master 北向 Proto 放在 `src/master/Proto/`，避免 Worker 依赖北向接口
- 跨模块 Proto 引用使用 `import "Proto/<file>.proto"` 路径
- 算法结果类型定义在 `plugin_runtime.proto` 的 `AlgorithmResult` 中
