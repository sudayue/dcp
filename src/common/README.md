# src/common — 公共基础能力

Common 只承载跨 Master、Worker 与 Plugin Process 共享且不包含业务策略的基础能力。

## 目录

| 路径 | 职责 |
|------|------|
| `Base/Uuid.h` | UUID v4 生成与校验 |
| `Config/YamlReader.h/cpp` | 通用 YAML 路径读取，不包含业务字段和默认值 |
| `Log/` | 日志宏、日志配置和初始化 |
| `Protocol/ProtocolValidation.h/cpp` | 跨协议边界的 route_key、UUID 校验 |
| `Protocol/MasterWorker/` | Master ↔ Worker 控制与执行协议 |
| `Protocol/WorkerPlugin/` | Worker ↔ Plugin 注册与运行协议 |
| `Protocol/operation_status.proto` | 统一内部操作状态 |

具体配置字段及默认值归各可执行模块的配置 Adapter；Master Job 模型归 `src/master/Job/`，Plugin 类型校验归
`src/worker/PluginManager/`。Common 不保存调度、注册表、Job 或 Execution 状态。

`Protocol/MasterWorker/scheduler.proto` 是旧同步执行协议的迁移期残留，内部调用方切换到
`worker_execution.proto` 后删除。

## CMake 目标

- `dcp::protocol`：共享 Proto。
- `dcp::protocol_validation`：共享协议字段校验。
- `dcp::config`：基础 YAML Reader。
- `dcp::log`：日志配置与初始化。
