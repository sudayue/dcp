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

当前程序为 `dcp_plugin_model`，通过 PluginHostApp/PluginRuntime 与 RPC 接收 Platform 执行节点正向交付的任务。
Model 宿主没有预置的具体模型身份，只从实例 YAML 选择模型包，不接受人工指定的 `plugin_id`。
部署时从仓库 SQL 基线生成 Schema 12 `plugin.db`，其中仅保留六列 `plugin` 身份表，不保存发布表或版本。
导入、检查和启动均由 ModelPackage 读取包内必填 `function_type`、`name` 和模型版本，
再由 ResolveModelIdentity 按 `plugin.function_type + plugin.external_name` 确认唯一身份。
类型转为 ASCII 小写，模型版本去除前导 `V/v` 并校验为合法语义版本；名称精确匹配，不猜测目录 ID。
运行 PluginRelease 的版本直接取实际包的规范化 `modelVersion`，同一身份更换合法模型版本无需修改 SQL。
缺身份及身份歧义明确失败，版本不参与静态查询，也不能用于消除歧义。
包若额外提供 `id`，只核对其与已匹配身份一致，不参与选择。对外摘要的 `version` 来自模型包，
`runtime_version` 独立描述包内运行库版本，不参与身份匹配。
`inspect` 输出已匹配身份和实际包摘要，不加载算法；`verify` 使用同一解析并检查动态库 ABI。

正式入口与声学一致，仅有 `config`、`inspect`、`describe_config`、`verify` 四项参数。
部署选择来自一份实例 YAML：model_dir、instance_name、endpoint、platform_endpoint、H/M/W，
以及可选 max_running 和 logging.level/console。max_running 省略时继承包声明，显式值必须为正且只能降低。
endpoint 同时用于监听和向本机 execution/combined 登记，不允许通配地址或动态端口。
静态身份库固定为安装根下 data/db/plugin.db，缓存和日志按组件及实例名派生，不允许路径覆盖。
旧 model_dir、地址、资源等独立 CLI 参数全部移除，不保留两套配置入口。

看门狗在现有启用实例完成启动后立即扫描一次 `plugins/model/models/`，之后每轮结束等待 **30 秒**再扫描。
周期是 `scripts/deploy/watchdog.py` 中的 `kModelScanInterval` 固定策略，不属于实例 YAML 配置。
`dcpctl plugin scan` 可以立即执行同一轮扫描；`--format=json` 返回 `instances`（新发现并启用的实例名）
和 `errors`（逐包失败原因）。命令完成表示配置和启用意图已发布，实际加载及登记仍由看门狗异步监督；
可通过 `dcpctl status plugins` 确认就绪状态，状态同时保留最近一次扫描错误。

自动发现仅处理非隐藏的直接子目录，每个目录须是完整的 `model_info.json + lib/` 包，目录名作为实例名。
先通过正式宿主匹配静态身份、检查容量与动态库 ABI，再生成同名实例 YAML、分配独立端口并持久启用；
不复制或改写原包、不写静态身份库，使用 Model 默认额度。缺失或歧义身份、坏包、非法实例名、符号链接及
跨组件重名按包报错，其他包继续扫描；修复后可等待下次周期或立即执行 `plugin scan`。
建议先复制到隐藏暂存目录，完整后原子改名为正式目录，避免扫描到复制中的包。

已有实例 YAML 的配置、端口及启用/禁用意图均保留，重复扫描不重新加载、不重置失败重试额度。
显式 `plugin import` 仍不自动启用。删除或替换已配置的包不会自动卸载或热替换运行中的动态库；
应先用既有停机命令完成维护。项目停止时只发现和保存意图，control 角色只配置实例；
恢复项目或切换到执行角色后才按启用意图启动，Platform 自身不扫描或加载算法。

`dcpctl plugin import` 复制外部包到 `plugins/model/models/<实例名>/`，同时生成
`plugins/model/conf/<实例名>.yaml`，不改写 model_info.json 或静态身份库，不自动启用。
YAML 是部署端口和 H/M/W 的唯一来源，安装状态不再复制 model_ports/model_resources。
导入在锁内从正式配置描述及本机监听选择空闲端口，包与配置发布失败一起回滚；重装/卸载保留配置。
Platform 地址切换通过既有候选与回滚流程更新 YAML 的绑定，不改包元数据。

示例配置（相对路径以安装根为基准，列出的 H/M/W 为默认值，可省略或单独覆盖）：

```yaml
model_dir: plugins/model/models/ocean_model
instance_name: ocean_model
endpoint: 127.0.0.1:8740
platform_endpoint: 127.0.0.1:8720
memory_max_mib: 2048
managed_memory_mib: 1024
working_memory_mib: 256
# max_running 可省略以继承包声明，不能超过包发布并发。
```

开发启动器进入 runtime/，先准备 runtime/data/db/plugin.db，model_dir 建议使用实际包的绝对路径：

```bash
./scripts/dev/run.sh dcp_plugin_model debug /path/to/model.yaml --inspect
./scripts/dev/run.sh dcp_plugin_model debug /path/to/model.yaml --describe_config
./scripts/dev/run.sh dcp_plugin_model debug /path/to/model.yaml --verify
./scripts/dev/run.sh dcp_plugin_model debug /path/to/model.yaml
```

inspect 只从 YAML 选择 model_dir，输出包和已匹配身份，忽略部署额度，不加载动态库。
describe_config 读取同一快照中的 H/M/W 和部署选择，检查包容量，不加载库或建立运行 UUID。
verify 读取 H/M/W、核验硬边界并加载库检查 ABI，不要求实例地址；正常运行由宿主检查固定 endpoint。
三种检查模式互斥，config 必填。排队、输入、结果容量仍来自外部包，期限、线程等内部策略不开放覆盖。
输入和成功输出仍支持任意合法 JSON，Model string_ref/cstr ABI、身份匹配及真实退出规则不变。

实际包的登记、导入和安装见 [接口参考](../../../docs/reference.md)。历史 P2 计划保留在整改归档，不作为当前设计依据。

`--inspect` 仅输出包与静态身份元数据，YAML 中的 H/M/W、并发或实例名不改变其输出；不要求部署额度。
`--describe_config` 使用与 verify/run 同一份 YAML 快照装配启动配置，合并默认值与覆盖值后校验 H/M/W 和实际并发不得超过
包发布能力，输出本实例资源摘要；不会加载动态库、创建服务线程或要求当前执行 cgroup。
verify/run 仍先验证内核硬边界。前台启动器对三类程序统一调用 `--describe_config`，不自行解析 YAML 业务字段。
H/M/W 为进程启动配置，其中 W 是每次执行采用的固定声明，任务请求不能覆盖；这些值不写入 model_info.json 或 RPC。

Model 宿主在加载动态库前要求静态身份的 `adapter=model`；其它合法身份不能借用该宿主装载。
包对象只保留实际加载/发布所需事实，目录是读取时局部变量，不保存派生名称或无消费者算法列表。

memory_max_mib、managed_memory_mib 和 working_memory_mib 使用整数 MiB（1 MiB=1048576 字节），
默认 H/M/W=2048/1024/256 MiB；三项可全部省略，也可单独覆盖，合并后仍须满足 0<M<H、0<W<M 和包容量要求。
旧 *_bytes 配置继续兼容；同一额度同时提供新旧字段时拒绝启动，运维 JSON 描述仍输出 *_bytes。
单次 W 不含输入
与结果；执行前另覆盖输入与两份最大 ABI 结果短暂共存的峰值。模型返回后立即消费原文，
结果预算随正文继续保留；动态库和不可精确计费的分配仍由自动识别的 cgroup v1/v2 硬边界约束。
