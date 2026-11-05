# 外部 Model 接入

DCP 宿主使用 C++20，外部 C++17 算法包无需重编。`string_ref` 保持
`int(const std::string&, std::string&)`，要求两侧使用兼容的 libstdc++11 ABI、运行库和调试配置；
`extern "C"` 不会消除 C++ 参数的 ABI 约束。`cstr` 保持 `int(const char*, char**)`，
输出由算法 malloc/strdup 分配、宿主 free，异常路径同样释放。语言标准变化不改变包格式、
成功码、默认签名或真实退出后卸载规则；不扩展旧 string ABI 或不同标准库支持。

本模块接入既定的 `model_info.json + lib/` 包，不向模型元数据加入 DCP 身份字段。

受管启动在业务初始化前建立 infra/process 运行记录、日志及本机管理端口，等看门狗授权后使用本代配置快照。
正常启动和 --describe_config 共用包/配置解析，实际描述由本进程发布；配置描述声明 YAML、元数据及身份库输入，
停止实例的描述缓存随输入变化失效。看门狗异常重启可核验接管存活实例，在途执行和日志继续；源配置变更需重启生效。

- `ModelPackage` 读取外部名称、版本、函数 ABI、容量和算法路径。
- `ModelLibrary` 独占动态库，支持 `string_ref` 与 `cstr`；隔离异常并释放 `malloc/strdup` 输出。
- `ModelPlugin` 是完整插件实体，拥有发布属性、业务执行及动态库。

model_info.json 可提供 `"success_return_codes": 200`，声明导出函数的唯一成功返回码。
该字段为 `int` 范围内的单个整数，缺省为 `0`；配置 `200` 后，返回 `0` 也按失败处理。
同一规则适用于 string_ref/cstr；成功结果仍须非空、符合容量限制且为合法 JSON。
输出正文的业务字段不参与返回码判断。非成功返回时，将函数返回值、失败 JSON 中整数 error_code
及非空字符串 error_message 合并为说明，例如“返回值 1, 错误码 301, 错误信息: 参数错误”；
字段缺失或类型不符时省略对应项，非 JSON 时仅保留返回值。
空结果、容量超限、非法 JSON、执行异常等 DCP 检查失败继续使用既有 DCP 错误说明。HTTP 失败统一使用
error_code/error_message，error_code 保持 DCP 公开错误码，原始输出保留为内部诊断。成功正文不改写。
日志使用普通中文文本，记录模型调用开始、原始返回码、耗时及失败原因；
标准异常只扫描并复制 what() 的前 4096 字节作为诊断，保留既有字节截断行为，不打印完整输入、输出。
算法已返回但输出超限的路径同样记录实际返回码；cstr 有界扫描只记录长度下界，不读取完整超限正文。
inspect 输出有效的 success_return_codes，便于核对包声明。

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
正式目录由 config/PROPOGATION.json、NOISE.json、REVERBERATION.json 组成，
经 config/plugin_catalogs.json 显式选择并生成 SQL，共有传播 14、噪声 13、混响 15 条静态身份。
混响 ID 7 的包名为 am_reverb_p_linux_lib，ID 10 为 am_reverb_e_kylin_lib_IOA；
ID 9 的 am_reverb_p_sm_kylin_lib_IOA 为独立身份，不作为其它包名的别名。
部署时从仓库 SQL 基线生成 Schema 12 `plugin.db`，其中仅保留六列 `plugin` 身份表，不保存发布表或版本。
导入、检查和启动均由 ModelPackage 读取包内必填 `function_type`、`name` 及可选模型版本，
再由 ResolveModelIdentity 按 `plugin.function_type + plugin.external_name` 确认唯一身份。
类型转为 ASCII 小写，模型版本取 `model_version`，字段缺失默认 1.0，显式空值、null 或非法版本拒绝；不再回退到 version。
模型版本去除前导 V/v 并校验；name 仍精确匹配，不猜测目录 ID，version 只描述运行库版本。
来源目录名不参与匹配；普通导入以 `name小写_function_type小写` 生成基础实例名，旧显式命名入口保留；自动扫描仍取目录名。
运行 PluginRelease 的版本直接取实际包的规范化 `modelVersion`，同一身份更换合法模型版本无需修改 SQL。
缺身份及身份歧义明确失败，版本不参与静态查询，也不能用于消除歧义。
包若额外提供 `id`，只核对其与已匹配身份一致，不参与选择。对外摘要的 `version` 来自模型包，
`runtime_version` 独立描述包内运行库版本，不参与身份匹配。
`inspect` 输出已匹配身份和实际包摘要，不加载算法；`verify` 使用同一解析并检查动态库 ABI。

正式入口与声学一致，仅有 `config`、`inspect`、`describe_config`、`verify` 四项参数。
部署选择来自一份实例 YAML：model_dir、instance_name、endpoint、platform_endpoint，
以及可选 max_running、execution_timeout 和 logging.level/console。max_running 省略时继承包声明，显式值必须为正且只能降低。
execution_timeout 是算法实际执行的看门狗期限，单位为整数秒，默认 1800（30 分钟），范围 1 至 2147483；
排队不计时，等待子调用及恢复许可时暂停计时，根调用绝对期限仍生效。到期会将 Runtime 标记为故障并请求宿主停止，
不承诺只取消当前任务。配置在启动时读取，修改后重启生效；旧配置省略该字段时沿用默认值。
导入和自动发现从原生 describe_config 读取默认执行期限，显式写入生成的实例配置，不在部署脚本另设默认值。
endpoint 同时用于监听和向本机 execution/combined 登记，不允许通配地址或动态端口。
静态身份库固定为安装根下 data/db/plugin.db，缓存和日志按组件及实例名派生，不允许路径覆盖。
旧 model_dir、地址、资源等独立 CLI 参数全部移除，不保留两套配置入口。

看门狗在现有启用实例完成启动后立即扫描一次 `plugins/model/models/`，之后每轮结束等待 **30 秒**再扫描。
周期是 `scripts/deploy/watchdog.py` 中的 `kModelScanInterval` 固定策略，不属于实例 YAML 配置。
`dcpctl plugin scan` 可以立即执行同一轮扫描；`--format=json` 返回 `instances`（新发现并启用的实例名）
和 `errors`（逐包失败原因）。命令完成表示配置和启用意图已发布，实际加载及登记仍由看门狗异步监督；
可通过 `dcpctl status plugins` 确认就绪状态，状态同时保留最近一次扫描错误。

自动发现仅处理非隐藏的直接子目录，每个目录须是完整的 `model_info.json + lib/` 包，目录名作为实例名。
先通过正式宿主匹配静态身份、检查容量与动态库 ABI，并在提交时核对同一 plugin_id 的 16 份实例上限，再生成同名实例 YAML、分配独立端口并持久启用；
不复制或改写包元数据和库正文、不写静态身份库，按交付规则设置脚本和动态库执行权限，使用 Model 默认额度。缺失或歧义身份、坏包、非法实例名、断链/循环/包外链接及
跨组件重名按包报错，其他包继续扫描；修复后可等待下次周期或立即执行 `plugin scan`。
建议先复制到隐藏暂存目录，完整后原子改名为正式目录，避免扫描到复制中的包。

已有实例 YAML 的配置、端口及启用/禁用意图均保留，重复扫描不重新加载、不重置失败重试额度。
显式 `plugin import` 仍不自动启用。删除或替换已配置的包不会自动卸载或热替换运行中的动态库；
应先用既有停机命令完成维护。项目停止时只发现和保存意图，control 角色只配置实例；
恢复项目或切换到执行角色后才按启用意图启动，Platform 自身不扫描或加载算法。

`dcpctl plugin import` 复制外部包到 `plugins/model/models/<实例名>/`，同时生成
`plugins/model/conf/<实例名>.yaml`，不改写 model_info.json 或静态身份库，不自动启用。
YAML 是部署端口和地址 的唯一来源，安装状态不再复制 model_ports/model_resources。
导入在锁内从正式配置描述及本机监听选择空闲端口，包与配置发布失败一起回滚；重装/卸载保留配置。
Platform 地址切换通过既有候选与回滚流程更新 YAML 的绑定，不改包元数据。

普通命令 dcpctl plugin import <来源目录或tar归档> 自动命名；导出目录可直接批量导入。
同一 plugin_id 已有实例时由客户端提示“是否再次导入？[y/n]”；确认后从基础名、_01 至 _15 分配空位，
最多保留 16 份，跨版本、停止、禁用和旧别名均计数。n 跳过，空输入重新询问，EOF 不创建重复实例，
`--yes` 可显式授权非交互重复导入。最终计数和名称分配在提交锁内复核，已有实例不重命名、不覆盖。

dcpctl plugin export <实例> 或 --all 将每个所选实例导出为独立
`dcp_plugin_model_<实例名>_v<发布版本>.tar.gz`；默认父目录为实际安装根/exports/，
可用 `--output-dir` 覆盖。
仅导出所有 Model 实例时使用 `dcpctl plugin export --all --type model`；
不带 `--type` 的 `export --all` 同样只包含 Model；`--type acoustic` 拒绝。`--type model` 仅适用于 --all，
不能与显式实例名混用；没有匹配实例时报错，不创建导出目录。
每轮生成带微秒时间戳的目录及 `export_result.json`，并显示最终绝对路径。
包内 `plugin.json` 声明类型、身份、版本、源实例名、兼容摘要及文件清单；原模型元数据、库、脚本和资源原样保存，
有效包内链接转相对链接。导入重新生成本机配置和端口，不携带源配置、身份库、缓存、日志或启用意图。
原生 inspect 与 describe_config 的 `runtime_compatibility` 包含 dcp_version、rpc_version、system、arch，
由 CMake 唯一版本来源生成，作为包来源追溯信息，不依赖安装清单保留构建信息。
迁移仅限 Model，显式声学实例导出和声学归档导入均拒绝；内置声学由既有 DCP 组件流程管理。完整用法见 reference.md。


示例配置（相对路径以安装根为基准）：

```yaml
model_dir: plugins/model/models/ocean_model
instance_name: ocean_model
endpoint: 127.0.0.1:8740
platform_endpoint: 127.0.0.1:8720
execution_timeout: 1800  # 单位秒，默认 30 分钟；按最长正常耗时留足余量。
# max_running 可省略以继承包声明，不能超过包发布并发。
```

开发启动器进入 runtime/，先准备 runtime/data/db/plugin.db，model_dir 建议使用实际包的绝对路径：

```bash
./scripts/dev/run.sh dcp_plugin_model debug /path/to/model.yaml --inspect
./scripts/dev/run.sh dcp_plugin_model debug /path/to/model.yaml --describe_config
./scripts/dev/run.sh dcp_plugin_model debug /path/to/model.yaml --verify
./scripts/dev/run.sh dcp_plugin_model debug /path/to/model.yaml
```

inspect 只从 YAML 选择 model_dir，输出包和已匹配身份，不加载动态库。
describe_config 另返回实际 model_dir 的绝对规范路径，供导出定位原始包；inspect 不携带部署目录。
describe_config 使用同一份配置快照核对实例选择、有效并发及 execution_timeout（秒），不加载库或建立运行 UUID。
verify 加载库检查 ABI，不要求实例地址；正常运行由宿主检查固定 endpoint。
三种检查模式互斥，config 必填。排队、输入、结果容量来自外部包；除 execution_timeout 外的期限、线程等内部策略不开放覆盖。
长任务还须放宽控制节点 platform.invocation_timeout，并同步核对客户端及代理的响应等待超时；
Job 总期限应覆盖预计排队、计算和结果交付。配置项不接受零、负数、小数、null 或超范围值，不支持无限等待。
输入和成功输出仍支持任意合法 JSON，Model string_ref/cstr ABI、身份匹配及真实退出规则不变。
前台启动器直接在独立 POSIX 会话启动正式程序，不为取得资源额度额外调用 describe_config。

实际包的登记、导入和安装见 [接口参考](../../../docs/reference.md)。历史计划不作为当前设计依据。

Model 宿主在加载动态库前要求静态身份的 `adapter=model`；其它合法身份不能借用该宿主装载。
包对象只保留实际加载/发布所需事实，目录是读取时局部变量，不保存派生名称或无消费者算法列表。

Model 不声明或估算单次工作空间；活动并发和业务容量沿用包及实例发布合同。
导入、自动发现和实例模板只生成部署选择。部署启动器清理同组派生进程，RSS 仅用于观测。

Model 执行日志只记录错误码、外部返回码及消息/诊断字节长度，不在规范化前输出模型原始错误正文。
