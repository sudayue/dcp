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

发布身份由静态目录的外部包映射确定；加载时校验实际算法路径、架构、ABI 和导出符号。

当前程序为 `dcp_plugin_model`，通过 PluginHostApp/PluginRuntime 与 v12 RPC 接收 Platform 执行节点正向交付的任务。
Model 宿主没有预置的具体模型身份，不读取实例 YAML，也不接受人工指定的 `plugin_id`。
部署时从仓库 SQL 基线生成 Schema 10 `plugin.db`；导入、检查和启动均由 ModelPackage 读取包内
必填 `function_type`、`name` 和模型版本，再由 ResolveModelRelease 只读匹配数据库的
`function_type + external_name + external_version`。类型转为 ASCII 小写，包版本去除前导 `V/v`；
名称精确匹配，不猜测目录 ID。仅唯一匹配成功才取得权威 `plugin_id`、`model_id` 和 DCP 发布版本，
缺失、类型不符或多条匹配均失败。包若额外提供 `id`，只核对其与已匹配身份一致，不参与选择。
`inspect` 输出已匹配身份和实际包摘要，不加载算法；`verify` 使用同一解析并检查动态库 ABI。

运行参数由统一部署流程通过 CLI 提供：model_dir、plugin_db、instance_name、listen_endpoint、
advertise_endpoint、platform_endpoint、payload_directory、log_file 和 max_running。
模型导入到 `plugins/model/models/`；每个实际导入模型独立分配端点、缓存与日志位置。
stdout/stderr 由看门狗单独捕获到顶层 `log/`。
Model 的外部 ABI 不接收线程预算，实例不使用 solver_threads；max_running 可按机器资源降低包声明的并发。
排队、输入和结果容量继承模型包合同，
RPC 线程、心跳、执行/停止期限及宿主会话、集合和缓存额度使用代码策略，不接受 CLI 覆盖。
Model 身份为目录中规范化的 function_type + id，例如 model.propogation.1。
目录名称可以重复，但类型、外部名称和外部版本必须唯一匹配，不能用包内 id 消除歧义。
model.invoke 的描述及 JSON 执行校验共用 ModelContract；包格式和 string_ref/cstr ABI 保持。

输入和成功输出都允许任意合法 JSON 值（对象、数组、字符串、数字、布尔值或 null），使用 kJson；外部函数宣告成功但返回非法 JSON 时映射为 execution_failed，不冒充成功。运行容量、期限和 Stop 由通用 Runtime 约束，ModelLibrary 的所有权覆盖实际执行尾部。

~~~bash
./build/debug/bin/dcp_plugin_model --model_dir=/path/to/model --plugin_db=db/plugin.db --inspect
./build/debug/bin/dcp_plugin_model --model_dir=/path/to/model --plugin_db=db/plugin.db --verify
./build/debug/bin/dcp_plugin_model --model_dir=/path/to/model --plugin_db=db/plugin.db \
  --instance_name=model_node01 --listen_endpoint=127.0.0.1:8740 \
  --advertise_endpoint=127.0.0.1:8740 --platform_endpoint=127.0.0.1:8720 \
  --payload_directory=plugins/model/data/model_node01/cache --log_file=plugins/model/logs/model_node01.log
~~~

实际包的登记、导入和安装见 [接口参考](../../../docs/reference.md)。历史 P2 计划保留在整改归档，不作为当前设计依据。

Model 宿主在加载动态库前要求静态发布的 `adapter=model`；其它合法身份不能借用该宿主装载。
包对象只保留实际加载/发布所需事实，目录是读取时局部变量，不保存派生名称或无消费者算法列表。
