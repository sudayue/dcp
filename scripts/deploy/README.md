# 全量安装与看门狗控制

部署入口用于已经解包的全量发布包，不自动下载算法。当前版本为 1.6.1，内部保留 platform、acoustic、model
三个组件的独立清单，公开打包入口不再接受组件选择。

`install.sh --prefix <安装父目录>` 是唯一安装入口，检查全量索引、架构、构建信息和共享资产后一次
仅安装，不启动进程或开启自启。默认父目录 `/opt` 对应实际安装根 `/opt/dcp`；`--prefix /custom` 对应 `/custom/dcp`。
`bin/dcpctl` 是统一命令入口；`dcpctl watchdog run` 在当前前台进程运行看门狗，systemd 和 manual
都使用这一命令。运行包的安装器、CLI 和看门狗支持 Python 3.7.9 及以上版本，仅依赖标准库。
管理客户端与常驻看门狗仍为独立进程；`tools/` 交付以下 Python 模块：

| 文件 | 职责 |
|---|---|
| component_manager.py | 组件文件、共享资产、安装/卸载与部署端口事务，配置 `.new` 与失败回滚 |
| model_import.py | Model 包发现、监听端口分配、静态身份核对与原子导入事务 |
| plugin_transfer.py | 每实例独立迁移包、版本化描述、安全 TAR 展开及批量来源发现 |
| deployment_state.py | 安装意图、PID 身份、安装根资产访问与短文件事务锁；各状态保留独立结构 |
| plugin_registry.py | Schema 12 预置 SQL 目录校验、身份登记及 generate/register 工具入口 |
| cli_render.py | dcpctl 终端表格与中文状态视图渲染，不修改原始 JSON 结果 |
| process_control.py | 命令解析、配置发现、状态查询、配置/组件文件事务及看门狗装配 |
| process_groups.py | 独立 POSIX 会话、RSS 观测与同组派生进程清理 |
| python_compat.py | Python 3.7 的线程上下文传递、路径包含判断和可缺失文件清理 |
| console_log.py | 有界 console 字节流写入与轮转 |
| watchdog.py | 常驻监督、受权限保护的本地 IPC、真实退出、有限重启及维护期间运行意图恢复 |
| managed_process.py / dcp_process_signal | 原生代次身份、控制端口、独立 scope、非子进程观察和 pidfd 强杀 |
| maintenance.py | 配置及组件维护的持久备份、提交标志与中断恢复 |

全量包的格式 4 `package.json` 独占构建信息和完整文件摘要、权限、相对链接，并索引三个组件清单。
格式 2 的 `manifests/{platform,acoustic,model}.json` 仅保留组件名、所需文件的路径字符串列表及必要插件定位、登记字段。
安装器兼容旧格式 2/3 的全量包。安装后的组件清单只保存组件名、实际文件归属及插件程序、配置根定位，
不保存构建、登记或 ABI 信息。源包的 registration 仅包含 plugin_id、display_name 和 adapter，
实际版本由程序或模型包提供。框架正文位于 `bin/`、`lib/`、`tools/`、`conf/`、`share/` 下，
插件程序和配置位于 `plugins/<组件>/`；运行数据位于 `data/plugins/<组件>/`，DCP 日志位于 `logs/plugins/<组件>/`，Model 包位于 `plugins/model/models/`。
Schema 与预置目录 SQL 位于 `share/dcp/`，运行包不交付目录 JSON 或 Model 实例模板。
共用工具和依赖库按内容共享。正式程序使用相对 RPATH 查找集中在 `lib/` 的运行依赖。
安装不核对源包的文件或组件清单摘要，允许现场修改脚本及保留备份、说明等额外文件；额外文件不参与安装。
源清单中的 SHA-256 可缺失或过期，安装时按实际内容建立已安装文件摘要，仅用于内容比较与后续卸载的本地改动识别。
发布归档旁的 `.sha256` 供交付时手动核对传输完整性，不作为安装前置条件。
C++ 标准库 `libstdc++.so.6` 与异常展开库 `libgcc_s.so.1` 按 CMake 实际编译器定位并随依赖闭包交付，不依赖生产机的旧 GLIBCXX/CXXABI 版本。
打包校验每个 ELF 需要的 GLIBCXX/CXXABI 版本，随包库缺失所需版本时直接失败。
glibc 和动态加载器仍由目标系统提供，构建机须遵守目标系统 glibc 基线。
交付包和安装树中的 Python/Bash 脚本、程序及动态库实体统一为 `0755`，配置、JSON、SQL 等普通文件为 `0644`；
直接执行的脚本提供 shebang。动态库使用真实版本文件与运行所需的 SONAME 相对软链接，正文只保存一份；不补开发链接使用的
无版本别名，例如 `libfmt.so.10` 指向唯一的 `libfmt.so.10.2.1`。
`tools/sqlite3` 是生产数据库查询使用的原生 CLI，通过 `$ORIGIN/../lib` 的 DT_RPATH
与正式程序共用唯一的 `lib/libsqlite3.so`，其运行依赖一并纳入最小闭包。
同步最终结果完整接收校验后移动交给 HTTP，发送缓冲实际释放后销毁正文，不创建最终结果文件或留存索引；Platform 的处理临时文件位于 `data/cache/`。旧 `data/results/` 数据保留，不参与启动与计算。
默认声学实例使用 `data/plugins/acoustic/acoustic/cache/`，原始输入副本位于 `data/plugins/acoustic/acoustic/input_snapshots/`；
自定义声学实例与 Model 部署装配使用 `data/plugins/<组件>/<实例名>/cache/`，模型包导入到 `plugins/model/models/`。
缓存中的 UUID 子目录只是一次启动的隔离空间，不是任务目录；旧代无持有者后清理受管文件和空目录。
顶层 `manifests/` 和 `data/db/plugin.db` 仍由框架维护，记录全局组件归属和插件静态身份。

DCP 文件日志保留原有 spdlog 写入及轮转：Platform 默认 `logs/platform.log`，声学模板与 Model 部署装配使用
`logs/plugins/<组件>/<实例名>.log`。stdout/stderr 由业务进程自身以固定大小字节块捕获到 `logs/console/<进程>.console.log`，
看门狗自身输出为 `logs/console/watchdog.console.log`，manual 与 systemd 一致。console 文件与 DCP 日志均为单文件 50 MiB、另保留五份归档；console 捕获不依赖换行，退出时排空尾部；`logging.console` 默认 false，显式开启时 DCP 日志也会出现在 console 捕获文件中。
保留 `conf/platform.yaml`、`conf/example.platform.yaml`、声学实例模板及初装、重装需要的 Schema/catalog SQL。
统一示例使用 `---` 分隔 combined、control、execution 三段完整配置；选择一段复制到 `conf/platform.yaml` 后修改，
不要直接使用示例文件启动。手动替换前停止当前节点；在线角色变更也可通过 `dcpctl role set` 处理。
源码只维护 `config/platform/example.platform.yaml`，构建从第一段 combined 生成默认 `conf/platform.yaml`。
通过 `dcpctl role set` 选角色时自动修改、校验同一份 `conf/platform.yaml` 并重启，不生成 control.yaml/execution.yaml。
开发文档、HTTP 示例、外部原核维护源码与修改清单不进入运行包，仍可在源码仓库使用。
安装包不交付 `share/licenses/`，源码与依赖缓存中的许可原文保留。安装后的卸载、启停和登记操作统一使用
`dcpctl`，不另外交付 `uninstall.sh`、`bin/start.sh`、`bin/stop.sh` 或 `register-plugin.py` 入口。

~~~bash
sudo ./install.sh --prefix /opt
sudo dcpctl role set combined
sudo dcpctl start
sudo dcpctl autostart enable
dcpctl watchdog status
dcpctl role show
dcpctl status all --format=json
/opt/dcp/tools/sqlite3 -readonly /opt/dcp/data/db/plugin.db '.tables'
dcpctl plugin disable acoustic
dcpctl plugin uninstall acoustic
dcpctl plugin install acoustic --source /path/to/full-package
dcpctl plugin enable acoustic
~~~

首次安装默认 manual，安装全部组件，生成 combined 配置及 acoustic 启用意图，完成后不启动进程、不注册或开启自启。
安装到可写目录可用普通用户；写入 /opt 等系统目录按操作系统权限使用 sudo。配置角色和地址后显式执行
`dcpctl start`；开机自启单独用 `sudo dcpctl autostart enable` 开启、`sudo dcpctl autostart disable` 关闭，
`dcpctl autostart status` 查询。enable/disable 不启动、停止或重启当前进程。
Model 宿主已安装时仍需放置实际模型包或显式导入，不启动空实例。
root 默认创建 `/usr/local/bin/dcpctl -> <实际安装根>/bin/dcpctl`，非 root 默认使用 `~/.local/bin/dcpctl`；
`--command-dir <目录>` 可指定入口目录。已有其他程序或指向其他安装根的入口会触发冲突错误，升级沿用已有入口。
`dcpctl` 解析自身软链接以定位安装根；入口目录位于 PATH 时可直接运行命令。
`--service-manager manual/systemd` 仅选择后续显式启动的管理方式；初装默认 manual，升级沿用现有方式，均不自动启动。
只有显式使用 systemd 启动或设置自启时才检查 root/systemd 并注册唯一 dcp-watchdog.service；普通 manual 安装不查询系统服务。
明确从既有 systemd 部署切换 manual 时才停用所属服务自启。命令入口安装前实际创建，失败时不停止旧代或写入安装树。
安装入口与 dcpctl 均解析自身软链接。安装失败撤销本次新建入口并恢复原有文件和入口。
多台默认 combined 是独立节点；组建当前集群需将计算节点设为 execution 并指定控制地址。

组件 install/uninstall 管理程序文件，实例 enable/disable 持久保存启动意图；start/stop/restart
只改变当前运行状态。control 不运行本机插件，但保留启用偏好。插件类型由实际程序可见；
运维实例名在安装根内全局唯一，不参与业务路由。
源码 `config/plugins/acoustic/example.yaml` 和包内 `plugins/acoustic/conf/example.yaml` 仅为声学模板，
不计入实例；声学实例文件使用 `acoustic.yaml` 等唯一名称。已有 `plugin.yaml` 仍按旧模板兼容处理。
Model 使用独立实例 YAML，已导入目录名就是运行实例名，导入时自动生成同名配置。
`dcpctl status` 在线读取看门狗持有的实际子进程状态/PID与重启额度，独立展示组件和实例管理意图。
离线状态可读取本机配置、进程记录和只读投影；目录中登记的发布不等于本机进程正在运行。
状态查询不调用远端插件 RPC，不返回远端实例统计。实时登记与租约以执行节点 PluginDirectory 为准。
投影采用格式 15，默认 `data/platform_runtime_v15.db`。状态查询核对格式与受管标记。
未指定投影路径且默认文件缺失时，依次只读回退 v14/v13/v12/v11/v10，并标为 historical。
生产库查看使用 `tools/sqlite3 -readonly <数据库路径>`；例如
`/opt/dcp/tools/sqlite3 -readonly /opt/dcp/data/platform_runtime_v15.db '.tables'` 查看运维投影中的表。
Model 组合身份来自目录中的 `function_type + id`，保留 `propogation` 拼写。包内 `model_info.json` 必须提供
非空 function_type；导入先按规范化类型和包名匹配 plugin 的 function_type + external_name，
通过同一只读快照确认唯一权威 model_id 和 plugin_id；身份缺失或歧义均失败，不接收手工插件 ID。
静态库只有 plugin 身份表，实际版本取包的 `model_version`，缺失时默认 1.0；显式空值、null 或非法版本拒绝，不再回退 version。新包版本不需要修改 SQL 或数据库。
外部名称只用于包到目录的唯一映射，运行路由仍使用规范 plugin_id 和 version。
模型 import 保留原包内容与 model_info.json，生成 plugins/model/conf/<实例名>.yaml，
在其中保存端口和地址，不写 plugin.db 或安装状态副本，不自动启用。
动态库 ABI 由 dcp_plugin_host 加载 Model 运行包后检查。

预置 Model 身份保存在源码 `resources/db/plugin_catalog.sql`，部署只执行 Schema/catalog SQL。
源码 `config/plugin_catalogs.json` 显式选择同目录的 `PROPOGATION.json`、`NOISE.json` 和
`REVERBERATION.json`，共 42 条身份（传播 14、噪声 13、混响 15）。开发时修改显式清单与资料后，生成并提交 SQL：

~~~bash
python3 scripts/generate_plugin_catalog.py
python3 scripts/generate_plugin_catalog.py --check
~~~

看门狗在现有启用实例完成启动后立即扫描一次 `plugins/model/models/`，之后每轮结束等待 **30 秒**再扫描。
周期是 `scripts/deploy/watchdog.py` 中的 `kModelScanInterval` 固定策略，不属于实例 YAML 配置。
`dcpctl plugin scan` 可以立即执行同一轮扫描；`--format=json` 返回 `instances`（新发现并启用的实例名）
和 `errors`（逐包失败原因）。命令完成表示配置和启用意图已发布，实际加载及登记仍由看门狗异步监督；
可通过 `dcpctl status plugins` 确认就绪状态，状态同时保留最近一次扫描错误。

自动发现仅处理非隐藏的直接子目录，每个目录须是完整的 `model_info.json + lib/` 包，目录名作为实例名。
先通过正式宿主匹配静态身份、检查容量与动态库 ABI，再生成同名实例 YAML、分配独立端口并持久启用；
不复制或改写包元数据和库正文、不写静态身份库，按交付规则设置脚本和动态库执行权限，使用 Model 默认额度。缺失或歧义身份、坏包、非法实例名、断链/循环/包外链接及
跨组件重名按包报错，其他包继续扫描；修复后可等待下次周期或立即执行 `plugin scan`。
建议先复制到隐藏暂存目录，完整后原子改名为正式目录，避免扫描到复制中的包。

已有实例 YAML 的配置、端口及启用/禁用意图均保留，重复扫描不重新加载、不重置失败重试额度。
显式 `plugin import` 仍不自动启用。删除或替换已配置的包不会自动卸载或热替换运行中的动态库；
应先用既有停机命令完成维护。项目停止时只发现和保存意图，control 角色只配置实例；
恢复项目或切换到执行角色后才按启用意图启动，Platform 自身不扫描或加载算法。

`plugin import/export` 仅迁移 Model 算法包，目标须已安装 DCP 和 Model 宿主；原始 Model 目录及 TAR/TAR.GZ/TGZ 仍可导入。
内置声学继续由 DCP 全量发布和既有组件安装、卸载及启停流程管理。声学实例不能导出，声学迁移包明确拒绝导入，
既不补装程序也不创建声学配置。Model 普通导入根据 `name小写_function_type小写` 自动命名。
同一 plugin_id 已有实例时提示“是否再次导入？[y/n]”；y 后从基础名、_01 到 _15 选空位，n 跳过，
空输入重新询问，EOF 不创建重复实例。`--yes` 可显式授权无人值守重复导入。
每个 Model 逻辑插件跨版本合计最多 16 份，停止、禁用和旧别名均计数；最终在提交锁内复核，自动扫描共享上限。
旧 import <别名> --source <目录> 用法保留，显式名称不被静默改写。原生 `--inspect` 或 `--describe_config` 失败时，在线和离线导入的逐包错误都保留有界的 stderr 尾部。

~~~bash
dcpctl plugin import /path/to/original-package
dcpctl plugin import /path/to/plugin.tar.gz
dcpctl plugin import /path/to/export-directory
dcpctl plugin export instance_a instance_b
dcpctl plugin export --all
dcpctl plugin export --all --type model
dcpctl plugin export --all --output-dir /mnt/backup
~~~


`export --all` 只选择已配置的 Model 实例，省略 `--type` 与显式 `--type model` 等价；
`--type acoustic` 不接纳。
`--type` 仅适用于 `plugin export --all`，不能与显式实例名混用；没有匹配实例时明确报错，不创建导出目录。
export 必须指定实例或 --all；默认进入实际安装根/exports/`dcp_plugins_YYYYMMDD_HHMMSS_微秒/`，
`--output-dir` 只覆盖父目录。每实例独立生成 `dcp_plugin_model_<实例名>_v<版本>.tar.gz`，
同目录 `export_result.json` 记录完成包及失败项，终端和 JSON 均报告绝对目录。
requested_instances 保存完整导出选择，finished 表示本轮已处理结束，completed 表示结束且无失败；中断时两者为 false，但已完成包仍可导入。
目录导入只处理清单中的完成包；没有清单时仅枚举直接子项。批量逐包提交，保留成功包，跳过或失败各有记录，
实际失败返回非零退出码。exports/ 属于用户导出资产，普通卸载及升级保留，根外输出目录不参与卸载。

`plugin.json` 在包内保存格式版本、类型、身份、发布版本、源实例名、`compatibility` 及文件清单，
识别不依赖文件名。原生 `runtime_compatibility` 包含 dcp_version、rpc_version、system、arch。
Model 包保留原始元数据及全部配套文件，不携带宿主程序、数据库或目录 SQL。
有效内链转相对链接，拒绝断链、循环、包外链接、路径穿越、重名成员、硬链接和特殊文件。
源端口、Platform 地址、实例 YAML、启用意图、数据库、缓存和日志不迁移；目标生成独立端口和默认配置，不自动启用或启动。

确认由客户端在维护锁外完成；服务端持有暂存至事务落定，最终编号、身份、上限和端口提交前重新复核。

Model 监听与发布地址为 `127.0.0.1:<实例 YAML 中的固定端口>`；缓存和日志分别位于
`data/plugins/model/<导入名>/cache` 与 `logs/plugins/model/<导入名>.log`。
每次启动从当前节点配置读取 Platform RPC 地址，部署状态不复制模型身份。
状态另行显示组件安装、实例启用、实际运行和失败/重启额度。组件与实例未运行时不伪造在线发布。
唯一 systemd 服务启动独立看门狗；旧 platform/plugin 服务模板不再正式交付。
完整配置、组件升级、发布元数据冲突及运维命令见 [reference.md](../../docs/reference.md)。

## 命令输出与插件身份

交互命令默认输出中文摘要和表格；操作命令只反馈操作结果，不展开内部 JSON。
自动化必须显式使用 `--format json`（也支持 `--format=json`），成功时 stdout 恰好一个完整 JSON 文档，
保留现有结果字段与层级；提示和告警写 stderr。默认格式不随终端或管道改变。
`status`、`watchdog status`、`plugin list`、`role show` 支持 `--verbose`；其他操作不接受详细模式。
JSON 始终保留完整结果，`--verbose` 不改变其结构。`watchdog run` 保持前台日志，不接受展示选项。

~~~bash
dcpctl status
dcpctl status plugin model_node01 --verbose
dcpctl plugin list
dcpctl role show
dcpctl status --format json
sudo dcpctl start --format json
~~~

`plugin list`、`watchdog status` 及批量启停的实例表列为“实例名、组件、插件 ID、启用、状态、PID”。同一个 `plugin_id` 的多个 Model 实例分别列行，
不同 ID 不按组件合并。声学 ID 取自正式程序 `--describe_config`，Model 则由 `--inspect` 读取包并匹配静态目录，
不从实例名、PID 或运维投影推测；
配置错误、组件已卸载或旧程序不能描述 ID 时显示“未知”并给出原因。Platform 的插件 ID 和启用列显示 `-`。
表格按中文及全角字符的显示宽度动态对齐，文本左对齐、PID 右对齐，列间两空格，不截断身份，不使用 Tab 或颜色。
路径、启动额度和长错误在表外展开，剩余额度表达“当前窗口剩余启动次数”，包含首次启动。

`status` 顶部显示“当前节点”的中文角色、本机地址、监督器和项目状态；execution 另列控制节点地址。
当前角色优先取监督器，离线时回退正式程序的配置描述；地址来自配置描述，失败时保留错误并明确显示未知，
不把历史投影中的角色当作当前配置。“本机实例”仅保留 Platform 等平台进程，列为“实例名、状态、PID”；插件统一放入“集群插件登记”。
状态查询在单次命令内复用发现结果与原生配置描述，最多并行运行 4 个描述进程；不跨命令缓存，配置错误保留原生诊断。
插件表列为“所属节点、实例名、插件 ID、版本、启用、进程状态、PID、登记”，按所属节点地址和实例名排序。
本机和远端插件均完整列出；已配置但未启动、禁用、失败或未确认登记的本机插件也留在同一张表中，不另设插件实例区。
combined/execution 的当前 v15 投影只有在节点实例、插件身份、端点、PID 和启动代次均匹配时，
才将本机监督信息附到对应登记行并标为“已登记”，同一插件只显示一次；远端当前快照登记行也标为“已登记”。
无法关联当前本机进程的登记、陈旧或历史快照标为“快照记录”，本机配置行标为“未确认”，不推断已经注销。
同名旧登记与当前未确认实例分别列行；仅凭地址或实例名不关联进程。启用、进程状态和 PID 仅显示本机监督事实，
远端及未关联的快照行显示 `-`，不把远端 PID 当成本机进程。投影缺失或损坏时仍展示本机配置、进程状态与错误。
插件实例 UUID 与完整来源保留在 `--verbose` 和 JSON 中，普通表不再重复显示长 UUID。

| 当前节点 | 普通视图的目录分区 |
|---|---|
| 控制节点（control） | “集群执行节点”和完整“集群插件登记”；该角色不启动的本机配置插件也在插件表中保留启用意图和进程状态 |
| 执行节点（execution） | “集群插件登记”明确标注仅覆盖本机执行节点，不额外查询全群；顶部列控制地址和 Platform 实例 |
| 控制兼执行节点（combined） | “集群执行节点”和完整“集群插件登记”；本机节点地址追加“（本机）”，插件通过所属节点地址区分 |

节点表列为“节点地址、状态、节点实例”，不截断地址或 UUID。
普通视图不再显示“所属范围”。combined 对本机节点采用本机完整目录，对远端节点采用集群汇总；
本机与集群目录不一致时显示提示，集群保留的旧插件记录不会冒充当前本机登记。节点地址及 Platform UUID
共同确认“（本机）”标记，不能仅凭地址把同端点的旧代标为本机。execution 的异常节点状态仍在普通视图提示。
既无登记又无本机配置时明确显示“无登记记录”；缺失、损坏、陈旧或历史投影以及未完成启动在普通视图保留提示。
投影角色与当前角色不同或格式为历史版本时，使用“投影节点记录”和“投影插件登记”，避免冒充当前角色目录。

`status --verbose` 增加“投影详情”，保留投影状态、文件路径、记录角色、Platform 实例和启动确认，
分别列出“节点来源记录”和“插件来源记录”，数据来源标为“集群汇总”“本机目录”或“历史记录”。
来源不一致时再列出缺失记录和字段差异；来源字段及节点报告序号不视为业务差异。
`status platform` 只显示本机平台进程，`status plugins` 不显示本机平台表，`status plugin <实例>` 按实例名筛选插件记录。
上述布局仅作用于终端视图，`--format json` 仍保留原始字段、层级和 `cluster/local` 记录。

~~~text
本机实例
实例名    状态     PID
platform  就绪  264035

集群插件登记
所属节点        实例名        插件 ID              版本   启用  进程状态     PID  登记
127.0.0.1:8720  acoustic      dcp.acoustic         1.6.1  是    就绪      264061  已登记
127.0.0.1:8720  model_node    model.propogation.1  -      否    已停止         -  未确认
192.0.2.1:8720  remote_model  model.propogation.1  1.6.1  -     -              -  已登记
~~~

监督器在线和项目运行分别显示；`stop` 停止项目但保留监督器，`watchdog stop` 才退出监督器。
离线状态依据已有 PID 身份检查，不凭配置默认值宣称进程已停止；无法确认的额度和运行事实显示未知。
JSON 保留原字段和层级；插件列表没有对应运行快照时 phase 为 unknown，pid、starts_in_window、
remaining_start_budget、budget_exhausted 为 null。真实快照中的 stopped、0、false 保持原值。
表格按字段读取相同事实，不以 PID 或 phase 推断整行可信度；可信遗留 PID 不提供监督器启动额度。
看门狗在线时，所有能穿越安装目录的本机用户都可执行 `status`、`watchdog status`、`plugin list` 和
`role show`。完整状态与展示所需信息由看门狗读取，安装状态和 PID 文件仍保持原权限；
`--runtime-db` 显式指定的文件始终由调用用户读取。离线查询遵循文件权限，受保护文件仍可能需要 sudo。
管理命令仅允许 root 或看门狗所属用户；服务端根据 SO_PEERCRED 校验，不根据客户端自报身份授权。
权限不足时提示准确的 sudo 命令，不绕过 IPC 执行离线维护。升级工具并重启看门狗后生效；
不要只修改旧版本 socket 的文件权限。
运行错误退出 1、参数错误退出 2；失败不输出成功 JSON。旧脚本依赖默认 JSON 的，升级前需补格式参数。

各查询和操作的默认格式如下；状态值按真实结果替换，失败不会输出成功文案：

| 命令 | 默认显示 |
|---|---|
| `status [all/platform/plugin <实例>/plugins]` | 当前节点角色与地址、监督器及项目状态、本机平台进程、统一插件登记表；全量查询附 Model 待导入说明 |
| `watchdog status` | 监督器在线情况、项目状态、角色、期望运行及启用实例，再列受管实例表 |
| `plugin list` | 组件安装状态表、实例身份及启用/运行状态表 |
| `role show` | 角色、本机 RPC、控制节点、HTTP；execution 的 HTTP 显示未启用 |
| `start/stop [all/platform/plugin <实例>]` | `<对象>当前状态：<实际状态>。`，重复 start 不虚构新启动 |
| `restart [all/platform/plugin <实例>]` | `<对象>重启操作完成；当前状态：<实际状态>。` |
| `start/stop/restart plugins` | `插件<操作>操作完成。`，随后列各实例及插件 ID、当前状态 |
| `watchdog start/restart` | 监督器在线或重启完成，并显示项目实际状态 |
| `watchdog stop` | `项目监督器及全部受管进程已停止。` |
| `role set <角色>` | `当前角色：<实际角色>。` |
| `plugin enable/disable <实例>` | `实例 <实例名> 已启用/已禁用。`，不等同于运行成功 |
| `plugin install <组件>` | `组件 <组件名> 安装完成。` |
| `plugin uninstall <组件>` | `组件 <组件名> 卸载完成；配置和用户数据已保留。` |
| `plugin scan` | `模型扫描完成，新发现并启用 N 个实例。`，附等待加载注册的实例及逐包错误 |
| `plugin import <模型目录名>` | `模型 <模型目录名> 导入完成。` |
| `plugin verify <实例>` | `实例 <实例名> 校验通过。` |
| `uninstall` | 卸载结果、安装目录、所属入口已清理，以及实际保留的顶层目录/文件 |
| `uninstall --purge` | 卸载结果及实际清除的安装目录 |

实例默认表头固定，中文状态和较长插件 ID 都参与列宽计算；没有 PID 时显示 `-`。
`--verbose` 在表外逐实例显示配置、程序、端点、期望运行、当前窗口启动次数/剩余额度、退出码及投影等已有信息，
并显示独立 POSIX 进程组号和同组进程 RSS；内存统计不触发终止或重启。
错误默认可见；未知运行状态、配置错误、失败和降级不会因为未指定详细模式而隐藏。

## 安装事务与进程记录

ComponentInstallation 在原组件管理工具内拥有安装计划、数据库事务和文件备份，文件与清单写入或数据库提交失败均回滚；暂存文件仅在本次独占创建的随机目录内清理，预存 `<文件>.pending` 文件、目录与链接均保留。配置 `.new`、共享资产归属及管理员配置保留规则不变。

校验返回完整的 `InstallationPlan`，每项写入用 `PlannedFile` 明确原件、目标、清单和可选渲染正文；连接、
SQLite 连接和未发布暂存文件由安装事务维护，文件原件统一由 FileJournal 保存及恢复，不再复制第二份临时备份。整套卸载每次校验返回新的 `UninstallationPlan`，锁前、短文件锁内及
停机后的双锁内继续分别复核；重新取得计划不重置已经执行的服务或文件回滚记录。

`ProcessTarget` 将程序、命令、PID 文件、配置路径与原生描述一起交付看门狗；`_MaintenanceSnapshot` 仅保存
维护期间的临时运行意图。配置回滚使用 `OriginalConfiguration` 保存正文、权限和纳秒时间戳。这些内部记录
不进入安装状态、PID 文件或 CLI/IPC JSON；终端按实际来源表达未知属性。
维护快照仅由 Watchdog 内部保存，实例序列不可改写。change_role、set_instance_enabled、change_component
统一暂停、恢复及失败处理；命令层只提供原有文件事务，不修改临时运行意图快照。
启用变更只提供一个写入端口，在短文件锁内原子修改目标实例并返回其原 bool。Watchdog 仅在提交成功后
保留旧值用于失败恢复；首次写入失败不执行回滚写入，回滚只修改该实例的 enabled，保留其他实例、端口和安装事实。
已接纳 hook 取消后等待文件线程及恢复实际结束，再释放所持串行锁；导入、校验和查询只持命令锁，
进程维护另持监督锁。关闭期间不启动新代。角色或启用变更失败按原意图恢复；
组件提交成功后启动失败保留提交事实，不声称已恢复旧组件文件。临时运行意图与持久启用仍分别维护。

ProcessRecord 由安装和进程控制工具共用。PID 必须是 JSON 正整数，布尔值、小数、字符串及非有限数等
无效记录在进程查询和发送信号前拒绝，不做类型转换且保留原记录。合法 PID、Linux 启动时间和实际程序路径
共同验证允许操作的进程；旧记录未包含 instance_id 时仍保持兼容。
安装意图与 PID 记录在 deployment_state.py 中分别维护；
Model 的端口和地址 只保存于实例 YAML，不把进程事实、资源配置或模型身份复制到安装意图。
看门狗持有子进程句柄并等待实际退出后回收记录，迟到退出不删除新代记录；旧记录仍存活时拒绝重复启动。
离线组件维护仍须检查遗留受管进程，socket 不存在不能证明程序已经退出。
打包检查 ELF 架构与相对 RPATH；包元数据的 RPC 版本直接取自公共执行 Proto 的带版本 package。

## 全量升级、定向装卸与角色配置

文件和状态事务共用安装根 `.dcp-lifecycle.lock`，竞争时立即失败，不跟随锁文件链接。看门狗维护命令串行，
客户端不能持文件锁等待 IPC。共享资产变更时全部既有所有者必须参加同一批量事务，内容/权限一致；
未参与所有者仍受保护。卸载仅删除未修改且无其他所有者的资产，保留配置、数据库、模型、数据和日志。

~~~bash
sudo ./install.sh --prefix /opt
dcpctl role set execution --rpc-endpoint 10.0.0.11:8720 --control-endpoint 10.0.0.10:8720
dcpctl role set combined --rpc-endpoint 127.0.0.1:8720 --http-port 8710
~~~

全量升级先校验完整包，再在锁外停止旧看门狗及子进程；实际退出后才更新文件、清单和登记事务。
升级保留角色、服务管理模式、禁用及显式卸载，不自动补装；仅显式 --service-manager 改变模式，切换 manual
时停用属于本安装根的服务开机启动。组件重装需要提供完整包 source，检查其目标系统、架构及实际共享文件冲突，
不绑定原包摘要、版本或构建模式；不缓存完整包。安装状态只保存全量安装标记、服务方式及启用/卸载意图，
旧状态中的原包和组件摘要在读取时转换为安装标记，下次保存时移除。
卸载删除、清单和卸载意图属于同一可回滚事务，在线时先暂停对应重启并确认实际退出。
安装完成即结束；端口冲突不阻断只安装，显式 start 才执行原有启动检查并报告失败。安装与升级均不自动恢复进程。
运行通过现有并发和业务容量限制间接约束内存，实例模板和 Model 导入不生成资源额度。
旧 YAML 未读取字段直接忽略；安装器保留用户配置并提供 .new，不调整并发默认值。

整套卸载使用 `dcpctl uninstall`；`dcpctl plugin uninstall acoustic/model` 仅卸载指定插件组件，保留整套管理能力。
以下为两种整套卸载方式，按需要选择一条：

~~~bash
sudo dcpctl uninstall
sudo dcpctl uninstall --purge
~~~

默认整套卸载先停止看门狗及全部受管进程，停止失败不继续删除；随后取消属于本安装根的 systemd 自启并删除
其服务定义、指向本安装根的命令软链接，以及全部组件清单中未修改的程序、共享库和工具。保留
`conf/`、`db/`、`data/`、`result/`、旧 `models/`、`log/`、`logs/`、`run/`，
以及插件内的 conf/data/logs/models 配置数据目录，同时保留改动过的受管文件及未登记文件；
删除安装清单和安装状态，生命周期锁与看门狗单例锁可能保留为空文件。之后可重新安装并继续使用保留的配置与数据库。
内置声学发布版本直接使用工程 `VERSION`；`--inspect`、清单登记、`--verify` 和运行登记使用同一版本。
Model 使用自身包版本。发布只按 `plugin_id + version` 登记，不计算或绑定包内容摘要。
项目尚未上线，不维护历史静态库迁移。开发环境需要重建时，使用当前 Schema/catalog SQL 生成新库，
并按需重新登记自定义插件身份；安装和宿主只接纳当前静态 Schema 12，拒绝其它格式。
展示名仍可缺失或为空，仅受 512 个 UTF-8 字节限制；允许空白和控制字符，JSON 和终端分别沿用既有转义。
Model 包名为非空身份匹配字段，非 Model 不保存包名；instanceName 的既有规则保持。
静态 Schema 12 与运维投影格式 15 是两个独立版本域。安装保留路径、文件归属与运行状态检查，不以源包摘要阻断安装。
`--purge` 显式删除整个经验证的安装根，包含上述保留内容；删除不跟随内部软链接清理根外目标。
清除时先隔离旧安装根，后续磁盘清理失败会返回非零并给出残留目录；此时项目已停机卸载，不回滚，也不影响同路径的新安装。
两种方式均检查服务和命令入口归属，保护其他安装，不另作交互确认。旧已安装程序没有此命令，须先用新包升级。
已有 systemd 部署升级和整套卸载时退役指向本安装根的旧 `dcp.service`、`dcp-platform.service` 和
`dcp-plugin@*.service`：停止实例、取消自启、清理失败状态并删除旧定义，再重载 systemd。
旧 `dcp.service` 的外链 Docs 字段随旧定义一并删除；当前运行包不提供外链 Documentation 字段。

role set 使用原生 yaml-cpp 配置工具生成并校验候选，不用 Python 正则修改 YAML。在线修改先暂停重启，
停止旧代后原子提交并启动；停止失败不改配置，启动失败恢复旧配置和启用集合并尝试恢复旧部署。
配置恢复逐文件尽力执行，某项替换或时间戳恢复失败仍继续其余项；仅从待恢复记录中删除完全成功项。
失败诊断保留各路径和原因，仍有未恢复项时不启动混合配置，也不宣称已恢复原部署。
已取消任务不恢复。修改本机 RPC 地址时同步更新原来绑定该地址的声学实例，显式远端绑定保留。
Model 每次装配从当前节点配置读取 Platform 地址，角色切换无需同步模型实例配置或改写模型包。
项目未运行时仅保存配置，下次启动生效。

## 停止期限和退出政策

看门狗先启动 Platform，收到本次原生就绪通知后再并发启动允许的实例；连接平台的插件须完成首次登记。
每阶段最多 60 秒，首次项目启动共用 120 秒截止；只有全体就绪才发送 systemd READY。端口冲突或配置失败报错，
不自动更换默认端口。

每个进程异常退出后等待 3 秒，300 秒内包括首次启动最多尝试三次；额度耗尽后锁存失败，时间窗口过去也不再自动尝试。
显式 restart 重置对应额度，正常维护停止不重启；Platform 异常退出先收敛旧插件，再重建平台和启用实例。
失败请求和旧任务不重放，运行中的无响应不增加健康检测或强杀。

项目 stop 先通知 Platform 关闭准入、取消任务，再通知插件停止并等待真实执行与通信尾部，监督器继续在线。
watchdog stop/restart 或监督器正常关停先按同一顺序排空项目，再退出监督器；异常退出保留业务供后继核验接管。
受管停止经原生控制端口进入既有 SIGTERM 流程。manual 期限后通过原生 pidfd 工具核验并强杀本代成员；
不支持安全强杀时明确停止未完成，保留记录并禁止替代启动；不退回裸 PID 强杀。
插件在登记前把实例 UUID 写入本代进程记录。看门狗确认该进程退出后，经 Platform 的本机管理端口通知执行端。
Platform 在排空期间仍接收退出确认，按原实例撤销路由，并在旧任务通信结束后完成回收。
主进程退出后继续等待同组派生进程；全部实际退出后才回收进程记录和代次。受监督进程不得主动脱离会话。
插件 Runtime 自身超出停止期限仍由
HostProcessExitGuard 以退出码 2 失败退出。

唯一服务采用 Type=notify、User=root、KillMode=mixed、TimeoutStartSec=150、TimeoutStopSec=90，
Restart=on-failure、RestartSec=3、StartLimitIntervalSec=300、StartLimitBurst=3。
业务实例、校验和前台运行均建立独立 POSIX 会话；systemd 受管实例另在初始化授权前通过 busctl 进入本代 transient scope。
scope 不依赖看门狗服务的停止，名称绑定安装根摘要和管理代次；能力不可用则启动失败，不回退。无需 Python D-Bus 库。
ExecStart 使用 `bin/dcpctl watchdog run`；升级同时识别属于本安装根的旧 `bin/dcp-watchdog` 服务定义。
安装器在服务的 `DCP_PYTHON` 环境变量中记录本次安装使用的 Python 绝对路径，避免 systemd 的 PATH
选中另一套旧解释器。`dcpctl` 优先使用该变量，未设置时仍从 PATH 查找 `python3`。
systemd 通过幂等 ExecStop/ExecStopPost 按持久停止意图收尾；异常退出保留独立 scope 并按原次数限制恢复监督器。
manual 使用同样的独立进程组清理，可由普通用户运行，不要求额外内核配置。

运行资料位于 `run/instances/<platform|plugin-实例>/<generation_id>/`：launch.json 记录本代启动目标、源配置及摘要，
config.yaml 是 0400 快照，process.json 由原生发布实际身份、阶段、运行描述和退出信息；current.json 指向当前代次。
`run/supervision.json` 保存同 boot 的运行意图、启动预算和未完成操作；`.pid` 仅是兼容摘要。
原生在初始化前取得实例锁、建立日志和管理端口，核验授权后才解析快照并初始化；未授权超过 120 秒自行退出。
管理 generation_id 与业务 UUID 独立，后者仍由程序自己生成。首次升级必须完整停旧启新，旧 PID 文件不支持无中断迁移。
接管核验 boot、PID namespace、PID/tick、程序 inode/device、运行用户、安装根、代次及本机控制端口。
接管不消费启动次数；Platform 缺失先收敛旧插件，部分插件缺失仅补启缺失实例；身份无法核验时阻止重复启动。
重启监督器不解除启动额度耗尽，旧 boot 记录不发送信号，投影不可用不终止已经接管的健康业务。
维护事务保存在 `data/supervision/`，提交前中断恢复原件，提交后保留提交事实，回滚失败保留备份且禁止混合启动。
FileJournal 在改变任何目标前建立完整去重路径计划，并按最长阶段名核对 4 MiB 元数据上限；超限不改目标。
维护记录独立于原生进程和管理消息的 64 KiB 上限。数据库、旁车、清单、安装意图及实际变更的命令入口均纳入计划。
原件仅保存一份，普通异常与进程中断共用恢复逻辑；SQLite 连接先回滚并关闭，再恢复文件。
显式模型导入把新建目录的设备号/inode、实例配置和暂存目录登记到同一事务；中断后先恢复，再允许扫描，
不会把未提交导入当作自动发现并启用。替换过的外来目录保留现场并报告恢复失败。
正常监督器 stop/start、watchdog restart、维护和启用变更均保留耗尽锁存；跨 boot 只清除不再可比较的单调时间值。
无活进程但额度耗尽时，恢复的监督器保持 degraded 在线以接受查询及明确 restart；监督器在线不表示业务全体就绪。
离线 restart all 在 bootstrap 后仍发送明确重启命令；start 不借此重置预算。

在线 `status` 对所有用户统一通过 IPC 读取原生实际运行描述，正常路径没有 describe_config 子进程。
源配置只比较正文摘要，变化显示“配置已变更，重启后生效”；删除、不可读独立显示，恢复原文后恢复未变。
运行描述冻结至本代退出，不因磁盘修改重解析或改写角色。详细视图包含源位置、启动摘要和代次，不返回配置原文。
启动/恢复中缺描述显示阶段；停止且无描述时才回退配置描述，按程序、配置及声明的外部输入指纹缓存成功和失败。
离线按权限核验原生记录，必要时最多四路描述并明确监督器离线；离线 stop 可安全收敛已登记的本代进程。
本机匹配的登记继续合并，远端、陈旧及无法匹配的记录单列。已退出进程的任务与失败请求不恢复。
开发部署迁移只停用服务文件明确属于当前安装根的旧平台/插件服务，不修改其他安装根。

真实服务验收使用独占 Ubuntu 26.04 Docker 容器，PID 1 为 systemd，运行时无网络。
脚本校验归档 SHA-256，消费实际完整包，验证默认声学计算、服务有限重启、本代全部进程停止、
systemd 到 manual 的迁移及无 flag 升级保留 manual；证据写入 build/verification。
不使用宿主安装根或宿主服务；Docker daemon、镜像构建及隔离容器权限需由验证环境提供。

~~~bash
python3 test/scripts/test_watchdog_systemd.py --build-image \
  --package build/dist/dcp-1.6.1-linux-x86_64-release.tar.gz
~~~

插件实例使用 `platform_endpoint` 连接本机 execution/combined 的 `platform.rpc_endpoint`，
由部署配置约定插件归属，不新增同机接入校验。execution 的 `platform.control_endpoint` 指向控制机；
插件不直接连接远端控制机。默认 combined 使用本机 8720；统一示例中 execution 使用 8721，
插件连接地址须同步修改。跨机器时使用各 Platform 所在机器可达的网卡地址，插件仍连接本机 Platform，
插件自身的监听/公布地址可保留回环地址。Model 的 platform_endpoint 由看门狗按本机 Platform 配置装配。
FastAcoustic 在代码中
固定公开 `calculate`，默认 max_running=8，在一个进程中共享 8 个求解线程，输入为已准备物理 JSON，不配置环境数据集。
它的实例 YAML 配置实例名、endpoint、platform_endpoint 和可选 max_running；内部容量和期限由代码维护。
身份库固定为安装根下 data/db/plugin.db，缓存、日志和快照按组件及实例名派生，不接受路径配置。

Platform 实例 YAML 配置角色、地址、HTTP 端口、插件 endpoint 主机允许列表及 invocation_timeout。
platform.invocation_timeout 控制同步 HTTP / Job 总期限；Model 实例 YAML 的 execution_timeout 控制算法看门狗。
两项均为整数秒，invocation_timeout 与 Model execution_timeout 均默认 1800（30 分钟），
范围 1 至 2147483，修改后重启生效；describe_config 输出有效秒数。
导入和自动发现读取原生默认值，在新实例 YAML 中显式写入 execution_timeout: 1800。
旧配置省略该字段时也采用 1800 秒，已有实例配置及角色/地址迁移保留显式值，不在扫描时重写已有实例文件。
长任务须同时放宽 Job 总期限和 Model 看门狗，并配套调整客户端及代理的 HTTP 响应等待超时。
Platform 缓存、投影和日志路径固定，describe_config 仍输出实际投影路径供看门狗使用。
配置描述失败时，部署命令及看门狗状态保留程序、配置路径、退出码和原生 stderr 的末尾 2048 字符；
原生成功时只解析 stdout 中的 JSON，不把诊断文本混入配置。
全部注册操作共用根与子调用规则，同插件与跨插件调用无需依赖授权；任务容量、RPC/接收/停止期限、清理周期和留存策略
由代码维护，不提供部署配置覆盖。Model 运行包由 dcp_plugin_host 加载，--config 指定实例 YAML，其中 plugin_config.model_dir 选择外部算法包并从固定身份库匹配模型身份，
`--inspect` 仅输出包与静态身份元数据，`--describe_config` 校验并输出启动资源与实际并发描述，
`--verify` 加载库检查 ABI；不接受手工 plugin_id。
正常启动由看门狗传入 --config；开发启动器和容器入口同样接收实例 YAML。
Model YAML 保存包路径、实例名、地址、execution_timeout 及可选 max_running；原生并发不能超过模型包发布合同。
输入、结果与排队容量仍来自模型包；活动许可不足时按现有 FIFO 排队，期限、取消、停止继续生效。
status --verbose 保留 POSIX 进程组和实际 RSS，不输出内存预算或计费。
原生 verify/run 与源码/容器启动器使用独立 POSIX 会话清理同组派生进程。


启动确认读取原生 Platform 描述中 projection_path 指向的本机格式 15 投影。watchdog 创建子进程后
保存 PID 和 /proc 启动 tick，先确认 Platform 的 PID/tick/角色/端点/ready，再匹配 local 中的插件 PID/tick 登记。
读取每 100ms 合并采样，提交单调年龄最多 5 秒；缺失、旧身份、陈旧或忙碌重试至原有 60/120 秒期限，
超时视为启动失败并回收本次子进程。子进程不继承 NOTIFY_SOCKET，只有 watchdog 在项目启动确认后发送 READY=1。
进程运行后继续用 wait() 观察退出，不以运行投影的变化触发重启。
status 在线与离线都读取投影并分别展示 process 与 registration 信息；cluster 展示控制端汇总，local 展示本机登记。


固定运行目录升级：全量安装器先停止旧看门狗并确认受管进程退出，在生命周期锁内依次迁移
`db/ -> data/db/`、`result/ -> data/results/`、`plugins/<组件>/data/ -> data/plugins/<组件>/`、
`plugins/<组件>/logs/ -> logs/plugins/<组件>/`、`log/ -> logs/console/`。SQLite 主库及 sidecar 随整个目录一起移动。
默认声学实例原有的 cache/、input_snapshots/ 在同一事务内归入 `data/plugins/acoustic/acoustic/`；
已空的旧目录移除，未知内容保留；实体目录目标已存在时拒绝覆盖，失败时恢复原布局。
配置、数据、日志、管理 JSON 和数据库允许稳定软链接；JSON 原子更新真实目标，数据库使用真实目录。
经过链接或包含链接的旧运行目录保留原位，不自动迁移或移动外部目标；其他实体目录仍按原规则迁移。
新旧实体目录同时存在或迁移失败时不覆盖或合并内容；文件安装失败时逆序恢复已移动目录。
锁文件仍为安装根内的稳定实体文件。默认卸载保留配置及外部数据，purge 仅移除安装根内的链接，不删除外部目标。
既有 YAML 原文保留，旧固定路径、solver_threads 等已移除字段不再读取；地址采用 endpoint；
Model 实例使用 YAML，不恢复旧任务。不通过手工仅替换二进制的方式跳过目录升级。

### 启动与状态读取优化

看门狗读取原生资源描述后，直接在独立 POSIX 会话启动实例，由正式初始化检查身份、ABI 和算法资源。
不再自动启动单独的 verify 进程；显式 plugin verify 和导入验证仍保留。正式初始化失败报告
startup_failed，具体原生诊断保留于所属 console 日志；描述阶段的配置错误保持原处理。
一次状态命令复用 manifest、实例发现和各配置的原生描述，Platform 描述同时用于投影路径和状态展示。
结果只在本次命令存活，下一命令重新读取；不将长期缓存作为配置事实来源。

Model 包允许指向包内现存目标的软链接，导入保留相对链接，包内绝对链接转换为可搬迁的相对链接；
拒绝指向包外、断开的或循环的链接。导入副本中的脚本和动态库实体设为 0755，不修改来源包。
日志目录可以链接到安装根外，console 在真实目录内写入和轮转；单个 console 文件和归档仍由轮转器维护为普通文件。
安装器、CLI 默认从 PATH 使用 python3，可选 DCP_PYTHON 覆盖两者；无需手动设置变量。
显式注册的 systemd 服务使用安装时的 Python 绝对路径。manual 接受普通合法路径，不套用 systemd 的路径字符限制；
systemd 单独转义路径，其中 WorkingDirectory 不支持换行的限制只在显式服务管理时检查。
