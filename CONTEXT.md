# DCP 领域语言

DCP 通过 HTTP v2 与平台 RPC v3 将任务派发到独立 Plugin Process。当前合同以 docs/architecture.md 为准。

## Language

**插件标识（Plugin ID）**：
稳定的小写字符串逻辑实现身份，例如 `acoustic.tl`；静态身份由 PluginIdentityResolver 只读解析。
_Avoid_: 进程 ID、实例 ID、模型目录编号

**来源与适配器（source / adapter）**：
`builtin`/`external` 表达来源，adapter 表达外部 ABI 适配方式；来源不建立另一条执行链。
_Avoid_: 运行状态、算法能力

**执行选择（Plugin Selection）**：
`plugin_id + version + package_digest + operation + 输入 schema` 固定一次执行；同时检查输出合同与字节预算。
同版本的摘要或业务合同不同属于冲突，不能透明回退或使用旧式类型路由键。
_Avoid_: endpoint、实例名、包路径

**插件实例标识（Instance ID）**：
一次 Plugin Process 启动生成的不可复用 UUID，用于租约、重注册和旧实例隔离。
旧实例的迟到心跳、失败或容量释放不能修改同端点的新实例；instance_name 仅用于运维展示。
_Avoid_: Plugin ID、PID

**RPC Endpoint**：
Worker 反向连接 Plugin Process 的固定地址。监听地址可以使用通配主机，发布地址必须可反连。
_Avoid_: Route Key、配置文件路径

**模型插件（Model Plugin）**：
由 `dcp_model` 接入的外部 `model_info.json + lib/` 包，通过 ModelLibrary 与 ModelExecutor 适配既定 Model ABI。
_Avoid_: IPlugin、Catalog 模型

**内置插件（Builtin Plugin）**：
具体独立程序及其执行器，例如 `dcp_acoustic_tl`；与 Model 共用 PluginRuntime、PluginHostApp 和 v3 协议。
_Avoid_: ZIP 模型、Model Plugin

**静态身份库（plugin.db）**：
Schema 6 的静态实现与发布登记库，不保存实时租约，不承担任务调度。
_Avoid_: RuntimeDb、插件注册表

**运行投影库（plugin_runtime.db）**：
Schema 5，由 Master 或 Standalone 写入的单向运维投影，只用于状态查看，不参与任务路由决策。
WorkerService 后台完整快照对账是唯一 Worker 写入路径；投影失败不回滚实时目录或任务状态。
_Avoid_: 业务权威库、插件目录

**实时目录（PluginDirectory / WorkerDirectory）**：
内存中的实例、租约、发布与容量权威；core 表达纯业务规则，runtime 管理同步与生命周期。

**容量配置（capacity profile）**：
实际实例的运行、排队和载荷限制；不同实例的容量独立保留，不能拼接各字段最大值。

**容量预留（Reservation）**：
一次本地派发的容量所有权。PluginReservation 固定准确实例，在回调与发起尾部退出后自动归还；
不能证明超时后的远端算法已停止，真实执行容量仍由 PluginRuntime 管理。

**报告源序号（report_sequence）**：
同一 Worker 进程递增的完整发布报告序号；目录拒绝零值、重复和过时报告，与数据库投影序号不同。

**Standalone**：
同进程组合正式 MasterApp 和 WorkerApp，组件之间仍走 localhost RPC，算法仍在独立插件进程执行。
