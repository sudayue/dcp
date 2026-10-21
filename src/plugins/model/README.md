# 外部 Model 接入

本模块接入既定的 `model_info.json + lib/` 包，不向模型元数据加入 DCP 身份字段。

- `ModelPackage` 读取外部名称、版本、函数 ABI、容量和算法路径。
- `ModelLibrary` 独占动态库，支持 `string_ref` 与 `cstr`；隔离异常并释放 `malloc/strdup` 输出。
- `ModelPlugin` 是完整插件实体，拥有发布属性、业务执行及动态库。

正式入口读取并核验 ModelPackage 和静态身份，构造 ModelPlugin；对象构造不加载动态库。
宿主先接管本代插件、冻结执行配置，再调用 InitializeResources 加载 ModelLibrary。
成功后丢弃待初始化的包，只保留发布属性和执行所需动态库。ModelLibrary 直接拥有动态库句柄、
导出函数和 ABI；释放实现留在 .cpp，不向作者接口传播动态加载实现。
ModelPlugin 只继承 Plugin，通过唯一 Execute 入口实现业务 JSON、期限及 ABI 结果校验。
运行机制与本代插件共享生命周期，超时或停止尚未实际退出时不会提前卸载动态库。
清洁重启重新构造插件并装载动态库，不复用已停止的一代。

插件身份由静态目录的类型与稳定外部名称确定，运行发布由该身份与实际模型包版本组成；加载时校验算法路径、架构、ABI 和导出符号。

当前程序为 `dcp_plugin_model`，通过 PluginHostApp/PluginRuntime 与 v13 RPC 接收 Platform 执行节点正向交付的任务。
Model 宿主没有预置的具体模型身份，不读取实例 YAML，也不接受人工指定的 `plugin_id`。
部署时从仓库 SQL 基线生成 Schema 12 `plugin.db`，其中仅保留六列 `plugin` 身份表，不保存发布表或版本。
导入、检查和启动均由 ModelPackage 读取包内必填 `function_type`、`name` 和模型版本，
再由 ResolveModelIdentity 按 `plugin.function_type + plugin.external_name` 确认唯一身份。
类型转为 ASCII 小写，模型版本去除前导 `V/v` 并校验为合法语义版本；名称精确匹配，不猜测目录 ID。
运行 PluginRelease 的版本直接取实际包的规范化 `modelVersion`，同一身份更换合法模型版本无需修改 SQL。
缺身份及身份歧义明确失败，版本不参与静态查询，也不能用于消除歧义。
包若额外提供 `id`，只核对其与已匹配身份一致，不参与选择。对外摘要的 `version` 来自模型包，
`runtime_version` 独立描述包内运行库版本，不参与身份匹配。
`inspect` 输出已匹配身份和实际包摘要，不加载算法；`verify` 使用同一解析并检查动态库 ABI。

运行参数由统一部署流程通过 CLI 提供：model_dir、plugin_db、instance_name、listen_endpoint、
advertise_endpoint、platform_endpoint、payload_directory、log_file 和 max_running。
每个导入模型独立运行一个进程，通用 Model 程序通过 model_dir 选择该实例的实际包，
通过 plugin_db 匹配静态身份。它们是该进程的必要输入，继续使用 CLI，不增加实例 YAML 或第二套配置入口。
服务分支直接建立 PluginProcessOptions，包含原生部署参数与日志路径，统一交给公共进程入口。
max_running 的 -1 在该边界表示继承包声明；非负值交由公共标量校验及发布容量约束接纳。
模型导入到 `plugins/model/models/`；每个实际导入模型独立分配端点、缓存与日志位置。
stdout/stderr 由看门狗单独捕获到顶层 `log/`。
Model 的外部 ABI 不接收线程预算，实例不使用 solver_threads；max_running 可按机器资源降低包声明的并发。
排队、输入和结果容量继承模型包合同，
RPC 线程、心跳、执行/停止期限及宿主会话、集合和缓存额度使用代码策略，不接受 CLI 覆盖。
Model 身份为目录中规范化的 function_type + id，例如 model.propogation.1。
展示名称允许重复；用于身份匹配的类型与稳定外部名称必须唯一命中，不能用版本或包内 id 消除歧义。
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

Model 宿主在加载动态库前要求静态身份的 `adapter=model`；其它合法身份不能借用该宿主装载。
包对象只保留实际加载/发布所需事实，目录是读取时局部变量，不保存派生名称或无消费者算法列表。
