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
| `Protocol/Common/` | 共享v4 Proto（common_v4.proto、execution_v4.proto） |
| `Protocol/Node/` | 节点控制、执行、登记、任务及数据协议 |
| `Protocol/Plugin/` | 插件运行与执行状态协议 |
| `Protocol/Acoustic/` | 独立声学v1完整/断面Proto与codec，平台转发不链接 |

具体配置字段、默认值和字段间校验归各可执行模块的 `*Config.cpp`；各 `App.cpp` 只负责组件装配和生命周期。
Job模型归 `src/platform/core/job/`，实例路由归 `src/platform/core/execution/`。Common 不保存调度、
注册表、Job 或 Execution 状态。

## CMake 目标

- `dcp_protocol_common_v4/node_v4/plugin_v4/task_v4/data_v4`：按边界拆分的内部v4协议。
- `dcp_protocol_acoustic_v1`：声场业务 Proto，独立共享库避免重复注册。
- `dcp_plugin_identity`（别名 dcp::execution_contract）、`dcp_execution_v4_codec`：有效发布合同、执行值和 RPC 适配。
- `dcp::config`：基础 YAML Reader。
- `dcp::log`：日志配置与初始化。

## v4执行与数据合同

`PluginOperation` 明确 Compute/Workflow 与 Public/Internal；`PluginAdvertisement` 将完整发布
和实例启用子集分开。发布一致性比较不受启用子集和实例容量变化影响。
`Execution/TaskScope.h` 是纯值合同，标识根/父任务、控制节点、执行节点和插件进程绑定。
`dcp_protocol_common_v4` 与 `dcp_execution_v4_codec` 独立验证这些字段、枚举、容量和父子关系。
正式服务使用v4，旧平台v3协议已删除；注册、子调用、准确作用域授权及执行退出报告均走正式链。
`Data/core`、`Data/runtime`、`Data/rpc`分别承载数据引用、生产者临时存储/租约和分块直取，
对应dcp_data_core/runtime/rpc窄目标。Plugin与Platform共用这些目标，通用插件不链接Platform实现。
声学线上字节上限统一在Protocol/Acoustic/MessageLimits.h，物理网格上限引用InputContract；
实例可以降低上限，不能扩大。内存峰值、窗口和存储额度由实际所有者维护，不能与消息上限混同。
