# src/platform/common — 公共基础能力

Common 只承载跨 Master、Worker 与 Plugin Process 共享且不包含业务策略的基础能力。

## 目录

| 路径 | 职责 |
|------|------|
| `Identity/Uuid.h` | UUID v4 生成与校验（stduuid 适配，第三方头只在 Uuid.cpp） |
| `Config/YamlReader.h/cpp` | 通用 YAML 路径读取，不包含业务字段和默认值 |
| `Log/` | 日志宏、日志配置和初始化 |
| `Plugin/PluginDescriptor.h` | 逻辑标识、精确发布、操作和业务 schema 的有效合同 |
| `Execution/` | 传输无关的同步执行值类型 |
| `Protocol/Common/` | 共享 v3 Proto（common_v3.proto） |
| `Protocol/MasterWorker/` | Master ↔ Worker 控制与执行协议 |
| `Protocol/WorkerPlugin/` | Worker ↔ Plugin 注册与运行协议 |
| `Protocol/Acoustic/` | 独立声场 v1 业务 Proto 与 SectionCodec，平台转发不链接 |

具体配置字段、默认值和字段间校验归各可执行模块的 `*Config.cpp`；各 `App.cpp` 只负责组件装配和生命周期。
Master Job 模型归 `src/platform/master/Job/`，Plugin 类型校验归 `src/platform/worker/Plugin/`。Common 不保存调度、
注册表、Job 或 Execution 状态。

## CMake 目标

- `dcp_protocol_common_v3/master_v3/worker_v3/plugin_v3`：v3 共享 Proto（按边界拆分）。
- `dcp_protocol_acoustic_v1`：声场业务 Proto，独立共享库避免重复注册。
- `dcp_plugin_identity`（别名 dcp::execution_contract）、`dcp_execution_rpc_codec`（别名 dcp::execution_rpc_codec）：有效发布合同、执行值和 RPC 适配。
- `dcp::config`：基础 YAML Reader。
- `dcp::log`：日志配置与初始化。

## v4 功能迁移合同

`PluginOperation` 明确 Compute/Workflow 与 Public/Internal；`PluginAdvertisement` 将完整发布
和实例启用子集分开。发布一致性比较不受启用子集和实例容量变化影响。
`Execution/TaskScope.h` 是纯值合同，标识根/父任务、控制节点、执行节点和插件进程绑定。
`dcp_protocol_common_v4` 与 `dcp_execution_v4_codec` 独立验证这些字段、枚举、容量和父子关系。
当前正式服务仍使用 v3；v3 编码器明确拒绝无法表达的 Workflow/Internal 元数据。
这些值合同不代表正式注册、子调用或作用域授权已经接线，也不新增平台调度状态。
