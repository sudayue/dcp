# 全量安装与看门狗控制

部署入口用于已经解包的全量发布包，不自动下载算法。当前版本为 1.6.1，内部保留 platform、acoustic、model
三个组件的独立清单，公开打包入口不再接受组件选择。

`install.sh --prefix <安装父目录>` 是唯一安装入口，校验全量索引、组件摘要、架构、构建信息和共享资产后一次
安装并启动。默认父目录 `/opt` 对应实际安装根 `/opt/dcp`；`--prefix /custom` 对应 `/custom/dcp`。
`bin/dcpctl` 是统一命令入口；`dcpctl watchdog run` 在当前前台进程运行看门狗，systemd 和 manual
都使用这一命令。管理客户端与常驻看门狗仍为独立进程；`tools/` 仅交付以下五个 Python 模块：

| 文件 | 职责 |
|---|---|
| component_manager.py | 组件文件、共享资产、Model 导入和静态登记的安装事务，配置 `.new` 与失败回滚 |
| deployment_state.py | 安装意图、PID 身份、安装根资产访问与短文件事务锁；各状态保留独立结构 |
| plugin_registry.py | Schema 8 静态身份目录、实际包摘要绑定及 generate/register 工具入口 |
| process_control.py | 命令解析、配置发现、状态查询、角色/组件维护及看门狗装配 |
| watchdog.py | 常驻监督、受权限保护的本地 IPC、真实退出与有限重启 |

全量包的格式 4 `package.json` 独占构建信息和完整文件摘要、权限、相对链接，并索引三个组件清单。
格式 2 的 `manifests/{platform,acoustic,model}.json` 仅保留组件名、所需文件的路径字符串列表及必要插件定位、登记字段。
安装器兼容旧格式 2/3 的全量包。安装后的组件清单只保存组件名、实际文件归属及插件程序、配置根定位，
不保存构建、登记或 ABI 信息。运行正文平铺在唯一的 `bin/`、`lib/`、`tools/`、`conf/`、`share/` 下，
共用工具和依赖库按内容共享。正式程序使用相对 RPATH 查找集中在 `lib/` 的运行依赖。
实体库权限为 `0755`，使用真实版本文件与运行所需的 SONAME 相对软链接，正文只保存一份；不补开发链接使用的
无版本别名，例如 `libfmt.so.10` 指向唯一的 `libfmt.so.10.2.1`。
`bin/sqlite3` 是生产数据库查询使用的原生 CLI，通过 `$ORIGIN/../lib` 的 DT_RPATH
与正式程序共用唯一的 `lib/libsqlite3.so`，其运行依赖一并纳入最小闭包。
保留 `conf/platform.yaml`、声学/Model 实例配置及初装、重装需要的 Schema/catalog；角色变更由原生配置工具处理。
开发文档、HTTP 示例、外部原核源码快照/补丁/SourceManifest、旧数据库迁移工具和数据不进入运行包。
这些资料仍可在源码仓库使用；旧库迁移从仓库显式调用 `scripts/deploy/migrate-plugin-db.py`，先在副本演练。
安装包不交付 `share/licenses/`，源码与依赖缓存中的许可原文保留。安装后的卸载、启停和登记操作统一使用
`dcpctl`，不另外交付 `uninstall.sh`、`bin/start.sh`、`bin/stop.sh` 或 `register-plugin.py` 入口。

~~~bash
sudo ./install.sh --prefix /opt
dcpctl watchdog status
dcpctl role show
dcpctl status all --format=json
/opt/dcp/bin/sqlite3 -readonly /opt/dcp/db/plugin.db '.tables'
dcpctl plugin disable acoustic_node01
dcpctl plugin uninstall acoustic
dcpctl plugin install acoustic --source /path/to/full-package
dcpctl plugin enable acoustic_node01
~~~

首次默认安装要求 root，创建并开机启用唯一 `dcp-watchdog.service`，安装完成立即启动。首次安装全部组件，
默认 combined，生成并启用 acoustic_node01。Model 宿主已安装时仍需导入实际模型并准备实例，不启动空实例。
root 默认创建 `/usr/local/bin/dcpctl -> <实际安装根>/bin/dcpctl`，非 root 默认使用 `~/.local/bin/dcpctl`；
`--command-dir <目录>` 可指定入口目录。已有其他程序或指向其他安装根的入口会触发冲突错误，升级沿用已有入口。
`dcpctl` 解析自身软链接以定位安装根；入口目录位于 PATH 时可直接运行命令。
使用 `./install.sh --prefix <目录> --service-manager manual` 运行相同看门狗，不配置系统服务或开机启动。
多台默认 combined 是独立节点；组建当前集群需将计算节点设为 execution 并指定控制地址。

组件 install/uninstall 管理程序文件，实例 enable/disable 持久保存启动意图；start/stop/restart
只改变当前运行状态。control 不运行本机插件，但保留启用偏好。插件类型由实际程序可见；
运维实例名在 conf/plugins 中全局唯一，不参与业务路由。
源码 `config/plugins/{acoustic,model}/example.yaml` 和包内 `conf/plugins/{acoustic,model}/example.yaml` 仅为模板，
不计入实例；实例文件使用 `acoustic_node01.yaml` 等唯一名称。已有 `plugin.yaml` 仍按旧模板兼容处理。
`dcpctl status` 在线读取看门狗持有的实际子进程状态/PID与重启额度，独立展示组件和实例管理意图。
离线状态可读取本机配置、进程记录和只读投影；目录中登记的发布不等于本机进程正在运行。
状态查询不调用远端插件 RPC，不返回远端实例统计。实时登记与租约以执行节点 PluginDirectory 为准。
投影采用格式 8，默认 `data/platform_runtime_v8.db`；运维读取核对格式与受管标记，不重建未知数据库。
生产库查看使用 `bin/sqlite3 -readonly <数据库路径>`；例如
`/opt/dcp/bin/sqlite3 -readonly /opt/dcp/data/platform_runtime_v8.db '.tables'` 查看运维投影中的表。
Model 组合身份来自 `function_type + id`，保留目录中的 `propogation` 拼写；包导入明确提供插件 ID。
模型 import 保留原包内容与 model_info.json，动态库 ABI 检查交给 dcp_plugin_model。
状态另行显示组件安装、实例启用、实际运行和失败/重启额度。组件与实例未运行时不伪造在线发布。
唯一 systemd 服务启动独立看门狗；旧 platform/plugin 服务模板不再正式交付。
完整配置、组件升级、摘要冲突及运维命令见 [reference.md](../../docs/reference.md)。

## 安装事务与进程记录

ComponentInstallation 在原组件管理工具内拥有安装计划、数据库事务和文件备份，文件与清单写入或数据库提交失败均回滚；暂存文件仅在本次独占创建的随机目录内清理，预存 `<文件>.pending` 文件、目录与链接均保留。配置 `.new`、共享资产归属及管理员配置保留规则不变。

ProcessRecord 由安装和进程控制工具共用。PID、Linux 启动时间和实际程序路径共同验证允许操作的进程。
安装意图与 PID 记录在 `deployment_state.py` 中分别维护；不把进程事实写入安装意图，既有持久化结构保持不变。
看门狗持有子进程句柄并等待实际退出后回收记录，迟到退出不删除新代记录；旧记录仍存活时拒绝重复启动。
离线组件维护仍须检查遗留受管进程，socket 不存在不能证明程序已经退出。
打包检查汇总具名 ELF 架构、相对 RPATH 与运行库要求。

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
时停用属于本安装根的服务开机启动。组件重装必须提供匹配当前完整包身份、架构与构建模式的 source；
不缓存完整包。卸载删除、清单和卸载意图属于同一可回滚事务，在线时先暂停对应重启并确认实际退出。
首次文件提交后的启动失败返回非零，停止本次进程和自动重启，保留安装内容及诊断。

role set 使用原生 yaml-cpp 配置工具生成并校验候选，不用 Python 正则修改 YAML。在线修改先暂停重启，
停止旧代后原子提交并启动；停止失败不改配置，启动失败恢复旧配置和启用集合并尝试恢复旧部署。
已取消任务不恢复。修改本机 RPC 地址时同步更新原来绑定该地址的实例，显式远端绑定保留。
项目未运行时仅保存配置，下次启动生效。

## 停止期限和退出政策

看门狗先启动 Platform，收到本次原生就绪通知后再并发启动允许的实例；连接平台的插件须完成首次登记。
每阶段最多 60 秒，首次项目启动共用 120 秒截止；只有全体就绪才发送 systemd READY。端口冲突或配置失败报错，
不自动更换默认端口。

每个进程异常退出后等待 3 秒，300 秒内包括首次启动最多尝试三次；额度耗尽后锁存失败，时间窗口过去也不再自动尝试。
显式 restart 重置对应额度，正常维护停止不重启；Platform 异常退出先收敛旧插件，再重建平台和启用实例。
失败请求和旧任务不重放，运行中的无响应不增加健康检测或强杀。

项目停止先通知 Platform 关闭准入、取消任务，再通知插件停止；等待真实执行与通信尾部后看门狗最后退出。
常规停止只发 SIGTERM，stop/restart 的 `--timeout` 按秒接收有限正数；超期报错并保留有效记录，不冒充退出。
初次启动未交付就绪时，仅可强制回收本次持有的未纳管进程。插件 Runtime 自身超出停止期限仍由
HostProcessExitGuard 以退出码 2 失败退出。

唯一服务采用 Type=notify、User=root、KillMode=mixed、TimeoutStartSec=150、TimeoutStopSec=90，
Restart=on-failure、RestartSec=3、StartLimitIntervalSec=300、StartLimitBurst=3。
ExecStart 使用 `bin/dcpctl watchdog run`；升级同时识别属于本安装根的旧 `bin/dcp-watchdog` 服务定义。
systemd 先通知看门狗有序收尾，外层期限负责回收本服务 cgroup 残留；看门狗自身退出同样有限重启。
manual 看门狗管理相同子进程，但没有 systemd 对看门狗自身的重启和最终 cgroup 回收。
开发部署迁移只停用服务文件明确属于当前安装根的旧平台/插件服务，不修改其他安装根。

真实服务验收使用独占 Ubuntu 26.04 Docker 容器，PID 1 为 systemd，私有 cgroup v2，运行时无网络。
脚本校验归档 SHA-256，消费实际完整包，验证默认声学计算、服务有限重启、整个 cgroup 停止、
systemd 到 manual 的迁移及无 flag 升级保留 manual；证据写入 build/verification。
不使用宿主安装根或宿主服务；Docker daemon、镜像构建及隔离容器权限需由验证环境提供。

~~~bash
python3 test/scripts/test_watchdog_systemd.py --build-image \
  --package build/dist/dcp-1.6.1-linux-x86_64-release.tar.gz
~~~

插件实例使用 `platform_endpoint` 连接节点。FastAcoustic 在代码中
固定公开 `solve_prepared_field` 和单求解并发，输入为已准备物理 JSON，不配置环境数据集。
它的实例 YAML 配置身份、三个 endpoint、求解线程、载荷/日志/快照路径，快照路径使用
`snapshot_directory`；内部额度和期限由代码维护。
公共路径相对安装根；快照目录按实例配置与启动工作目录解析，默认值见声学插件 README。

Platform 实例 YAML 只配置角色、地址、名称、HTTP 端口、数据/日志路径及插件 endpoint 主机允许列表。
跨插件 Internal 调用使用 `task_dependencies` 明确授权；任务容量、RPC/接收/停止期限、清理周期和留存策略
由代码维护，不提供部署配置覆盖。Model 保留 `model_dir`、`plugin_id`、`enabled_operations` 和
环境并发上限 `max_running`，后者不得超过模型包发布合同；发布合同的输入、结果与排队容量仍来自模型包。
