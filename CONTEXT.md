# DCP 领域语言

当前事实以 [架构](docs/architecture.md)、[接口参考](docs/reference.md) 和 [AGENTS.md](AGENTS.md) 为准。
DCP 采用 HTTP v4、Platform/插件 RPC v13；算法在独立 Plugin Process 执行。

## 身份与选择

- **Plugin ID**：稳定的逻辑实现身份，例如 `dcp.acoustic`，不是进程、实例或包路径。
- **PluginRelease / PluginSelection**：`plugin_id + version` 确定发布，selection 再固定 operation。
  目录中的完整定义维护输入/输出 encoding；同语义版本的不同文本或操作合同不能透明替换。
- **Instance ID**：一次进程启动生成的 UUID。租约、任务绑定、回调和容量归还核对准确实例，
  旧实例不能修改同 endpoint 的新实例。instance_name 只用于部署和运维展示。
- **RPC Endpoint**：Platform 或插件的通信地址。监听可使用通配主机，发布地址必须可达；地址不是身份。
- **Model Plugin**：`dcp_plugin_model` 加载 `model_info.json + lib/`，ModelLibrary/ModelPlugin 保持既定 Model ABI。
  包内 function_type 必填；规范化类型、外部包名和模型版本唯一匹配静态目录，由数据库提供 id/plugin_id。
  外部名称只用于包映射，不是运行路由身份。导入名即实例名，不使用实例 YAML 或手工 plugin_id；
  同模型可重复导入不同名称，固定本机端口保存在安装状态 model_ports，导入不自动启用。
- **Builtin Plugin**：具体独立程序及其执行器，例如 `dcp_plugin_acoustic` 的 `calculate`；
  与 Model 共用 PluginHostApp、PluginRuntime 和 v13，不引入来源分类或另一条执行链。

## 权威与容量

- **静态身份库 plugin.db**：Schema 12 的只读身份、组合键和加载 adapter；仅 plugin 维护身份与外部包名，实际发布版本来自程序或模型包；不保存实时租约或参与调度。
  构建与部署执行 resources/db/plugin_schema.sql 和预置 plugin_catalog.sql；目录 JSON 仅为源码资料，
  开发生成器更新 SQL 并用 --check 核对。Model 导入按既有静态身份匹配并复制包，不写数据库。
- **运维投影 platform_runtime_v12.db**：独立格式 12，NodeProjection 将完整快照单向投影到 SQLite；
  投影失败不回滚实时目录或任务状态，也不能用于选择和授权。
- **PluginDirectory / NodeDirectory**：内存中的实时实例、租约、发布与容量权威；服务管理同步和生命周期。
- **容量配置**：真实实例的运行、排队、输入和结果限制，不拼接多个实例各字段的最大值。
- **Reservation / NodeLease**：预留准确实例的存活会话容量；候选选择尚未持有计数。
  业务通知结束不证明算法退出，信用与资源在相应真实执行、通信和捕获尾部结束后归还。
- **活动许可**：执行节点在同一账本原子占用节点和准确实例的活动额度；同一任务的递增序号区分等待、已取得和已释放。
  插件在进入业务前取得许可，等待子调用时释放，恢复业务、准备输入或消费结果前重新申请。
- **report_sequence**：同一执行节点进程递增的完整发布报告序号，拒绝零、重复和过时报告；不同于数据库投影序号。

## 直接交付与独立完成事实

PlatformApp 按 combined/control/execution 装配正式组件。combined 在同进程直接发布根任务；
分离 control 通过 PublishTask 向 execution 发布，execution 通过 ExecuteTask 向准确插件实例推送输入。
插件完整接收输入后用 ClaimExecution 取得一次执行权，结果沿原流返回；没有等待领取队列或反向正文连接。
所有插件只实现 Plugin::Execute，可在同一次执行中组合本地计算、子调用和结果处理。
子调用继承冻结选择与父期限，使用 InvokeChildStream 沿父节点和控制端中转。

完整结果接管、原报告确认、逻辑完成、真实算法退出、通信排空和文件释放分别表达。
TaskReport 只含交付元数据或失败事实；TaskOutcome 拥有本地结果正文。
查询错误不能证明未启动、授权成功、结果接管或 Drained；合法远端失败可被完整接管，本地协议拒绝不能获得 ACK。
