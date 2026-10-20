# 外部 Model 接入

本模块接入既定的 `model_info.json + lib/` 包，不向模型元数据加入 DCP 身份字段。

- `ModelPackage` 读取外部名称、版本、函数 ABI、容量和算法路径。
- `ModelLibrary` 独占动态库，支持 `string_ref` 与 `cstr`；隔离异常并释放 `malloc/strdup` 输出。
- `ModelPlugin` 是完整插件实体，拥有发布属性、业务执行及动态库。

正式入口读取并核验 ModelPackage 和静态身份，构造 ModelPlugin；对象构造不加载动态库。
宿主先接管本代插件、冻结执行配置，再调用 InitializeResources 加载 ModelLibrary。
成功后丢弃待初始化的包，只保留发布属性和执行所需动态库。ModelLibrary 直接拥有动态库句柄、
导出函数和 ABI；释放实现留在 .cpp，不向作者接口传播动态加载实现。
ModelPlugin 同时继承 Plugin 和 PluginExecutor，直接实现业务 JSON、期限及 ABI 结果校验。
运行机制与本代插件共享生命周期，超时或停止尚未实际退出时不会提前卸载动态库。
清洁重启重新构造插件并装载动态库，不复用已停止的一代。

发布按逻辑插件身份和包版本登记；加载时校验实际算法路径、架构、ABI 和导出符号。

当前程序为 `dcp_plugin_model`，通过 PluginHostApp/PluginRuntime 与 v12 RPC 接收 Platform 执行节点正向交付的任务；静态身份由 ResolvePluginRelease 从 Schema 10 plugin.db 只读查询。
实例 YAML 明确 model_dir、plugin_id、instance_name 和端点；plugin_id 必须选择权威目录组合身份，包版本来自实际元数据，instance_name 只用于展示。
`--describe_config` 返回当前配置选择的 `plugin_id` 和 `instance_name`，不加载模型或访问静态登记库；运维表据此区分同插件多实例。
其余公开设置只有 plugin_db、payload_directory、log_file、enabled_operations 和 max_running。
可选 logging.level/console 选择日志等级和终端输出，日志滚动容量与归档数量使用代码策略。
安装模板位于 `plugins/model/conf/`，模型导入到 `plugins/model/models/`，Model 身份目录位于
`plugins/model/share/catalog/`。实例临时载荷缓存位于 `plugins/model/data/model_node01/cache/`，
DCP 滚动日志位于 `plugins/model/logs/model_node01.log`；stdout/stderr 由看门狗单独捕获到顶层 `log/`。
Model 的外部 ABI 不接收线程预算，实例不使用 solver_threads；max_running 可按机器资源降低包声明的并发。
排队、输入和结果容量继承模型包合同，
RPC 线程、心跳、执行/停止期限及宿主会话、集合和缓存额度使用代码策略，不接受 YAML 或 CLI 覆盖。
未列出的 YAML 字段不读取；旧策略字段应从实例配置中删除。CLI 保留部署参数与 inspect、verify、describe_config 工具动作。
目录来自显式清单中的 JSON，Model 身份为规范化 function_type + id，例如 model.propogation.1。名称允许重复且不参与身份；包若同时声明 function_type/id，必须与选择一致。
model.invoke 的描述及 JSON 执行校验共用 ModelContract；包格式和 string_ref/cstr ABI 保持。

输入和成功输出都允许任意合法 JSON 值（对象、数组、字符串、数字、布尔值或 null），使用 kJson；外部函数宣告成功但返回非法 JSON 时映射为 execution_failed，不冒充成功。运行容量、期限和 Stop 由通用 Runtime 约束，ModelLibrary 的所有权覆盖实际执行尾部。

~~~bash
./build/debug/bin/dcp_plugin_model --config=/path/to/model-instance.yaml --describe_config
./build/debug/bin/dcp_plugin_model --config=/path/to/model-instance.yaml --verify
./build/debug/bin/dcp_plugin_model --config=/path/to/model-instance.yaml
~~~

实际包的登记、导入和安装见 [接口参考](../../../docs/reference.md)。历史 P2 计划保留在整改归档，不作为当前设计依据。

Model 宿主在加载动态库前要求静态发布的 `adapter=model`；其它合法身份不能借用该宿主装载。
包对象只保留实际加载/发布所需事实，目录是读取时局部变量，不保存派生名称或无消费者算法列表。
