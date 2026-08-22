# DCP 领域语言

DCP 将模型算法和通用算法封装为独立 Plugin Process，并通过统一静态身份、运行实例身份和路由键完成注册、发现与任务执行。

## Language

**插件标识（Plugin ID）**：
`plugin.db` 中分配的稳定外部身份，也是执行链最终使用的数字身份。
_Avoid_: 进程 ID、实例 ID、模型目录编号

**插件类型（Plugin Kind）**：
插件的宿主类别，只允许 `model` 或 `host`。类型参与静态身份解析和路由键生成。
_Avoid_: 运行状态、算法能力

**路由键（Route Key）**：
由类型和 Plugin ID 组成的执行路由，格式为 `model/<plugin_id>`、`host/<plugin_id>`，subtype 非空时为 `type/<subtype>/<plugin_id>`。
_Avoid_: endpoint、实例名、包路径

**插件实例标识（Instance ID）**：
一次 Plugin Process 启动的不可复用身份，用于租约、重注册和旧实例隔离。
_Avoid_: Plugin ID、PID

**RPC Endpoint**：
Worker 反向连接 Plugin Process 的固定地址。监听地址可以使用通配主机，发布地址必须可反连。
_Avoid_: Route Key、配置文件路径

**模型插件（Model Plugin）**：
由 `dcp_model_host` 加载的外部模型包，包内提供 `model_info.json` 和算法动态库。
_Avoid_: IPlugin、Catalog 模型

**Host 插件（Host Plugin）**：
由 `dcp_plugin_host` 加载的 IPlugin 包，使用 `plugin.yaml` 和 C++ 插件 ABI。
_Avoid_: ZIP 模型、Model Plugin

**静态身份库（plugin.db）**：
Schema v5 只读数据库，以 `(type, subtype, plugin_id)` 复合主键保存静态身份与启用状态，不保存运行状态。
_Avoid_: RuntimeDb、插件注册表

**运行投影库（plugin_runtime.db）**：
Master 或 Standalone 写入的单向运维投影，只用于状态查看，不参与任务路由决策。
_Avoid_: 业务权威库、插件目录
