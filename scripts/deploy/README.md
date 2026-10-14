# 组件安装与进程控制

部署入口用于已经解包的组件，不扫描或自动下载算法。

- install.sh --prefix <完整安装根>：验证 package.json、目标架构、摘要与文件边界后安装。
- uninstall.sh <组件>：仅处理本组件未修改且无其他所有者的资产，保留配置、数据库和用户数据。
- component_manager.py：文件清单、共享资产、配置 .new、安装回滚与内置发布登记事务。
- plugin_registry.py / register-plugin.py：Schema 8 权威目录导入及按插件 ID 显式不可变发布登记，不整体覆盖静态库。
- migrate-plugin-db.py：旧库按明确映射在副本迁移；启动/安装不自动迁移生产库。
- dcpctl / process_control.py：从组件清单定位程序，按唯一实例 YAML 启停/检查；PID、启动时间和 executable 一起校验。

~~~bash
./install.sh --prefix /opt/dcp
/opt/dcp/bin/dcpctl start platform
/opt/dcp/bin/dcpctl start plugin acoustic_node01
/opt/dcp/bin/dcpctl status all --format=json
/opt/dcp/bin/dcpctl stop plugin acoustic_node01
/opt/dcp/uninstall.sh acoustic
~~~

插件类型由实际可执行程序可见；运维实例名在 conf/plugins 中全局唯一，不参与业务路由。
`dcpctl status` 分别报告本机进程状态/PID、配置文件、端点与只读目录投影；目录中登记的发布不等于本机进程正在运行。
状态查询只解析本地配置并读取投影，不调用远端插件 RPC，也不返回远端实例统计。实时登记与租约以执行节点 PluginDirectory 为准。
投影采用格式 8，默认 `data/platform_runtime_v8.db`；运维读取核对格式与受管标记，不重建未知数据库。
Model 组合身份来自 `function_type + id`，保留目录中的 `propogation` 拼写；包导入明确提供插件 ID。
模型 import 保留原包内容与 model_info.json，动态库 ABI 检查交给 dcp_model。
包内 systemd 模板不会被自动写入系统或启用；dcp-plugin@ 在前台 exec 具体进程。
完整配置、组件升级、摘要冲突及运维命令见 [reference.md](../../docs/reference.md)。

## 安装事务与进程记录

ComponentInstallation 在原组件管理工具内拥有安装计划、数据库事务和文件备份，文件与清单写入或数据库提交失败均回滚；暂存文件仅在本次独占创建的随机目录内清理，预存 `<文件>.pending` 文件、目录与链接均保留。配置 `.new`、共享资产归属及管理员配置保留规则不变。

ProcessRecord 由安装和进程控制工具共用。安装检查同一次进程是否仍存活，控制信号还要求实际程序路径匹配。ManagedProcess 负责启停、状态查询和纳管失败回收；常规停止仅发 SIGTERM，强制回收仅针对本次创建但尚未纳管的子进程，迟到停止不删除新一代记录。打包检查以具名 ELF 检查结果汇总架构、相对 RPATH 与运行库要求。

## 批量升级和共同锁

安装、卸载、Model 导入与进程启停共用安装根 `.dcp-lifecycle.lock`，竞争时立即失败；不跟随锁文件链接。共享资产内容改变时，所有既有所有者须在同一个批量安装中参与，批内内容/权限必须一致；未参与所有者仍受保护。

~~~bash
python3 /path/pkg-a/tools/component_manager.py install --source /path/pkg-a --source /path/pkg-b --prefix /opt/dcp
~~~

所有包先完成校验，再统一写文件、清单和静态登记事务；任何写入或提交失败恢复所有参与组件。`install.sh --source /path/pkg-b --prefix /opt/dcp` 可将当前解包组件与第二组件一起安装。

## 停止期限和退出政策

常规 dcpctl 仅发送 SIGTERM；插件默认等待 describe_config 的 shutdown_timeout/1000 + 10 秒，平台默认 60 秒。stop/restart 支持 `--timeout <有限正秒数>`；届满报错且保留仍有效的进程记录，不发 SIGKILL。启动纳管失败仅对本次创建的未纳管子进程在清理期限后升级信号。

插件 Runtime 自身超出 shutdown_timeout 时，由独立 HostProcessExitGuard 以退出码 2 强制失败退出；这与 dcpctl 超期报错不同。systemd 模板采用有限 TimeoutStopSec=60、SendSIGKILL=yes；超出外层期限由 systemd 对 control-group 强制终止，这是明确的故障收敛政策。

插件前台启动校验 shutdown_timeout/1000 + 10 小于 DCP_SYSTEMD_STOP_TIMEOUT_SEC（模板 60），不满足时拒绝启动。内部停止期限由代码固定，describe_config 继续输出该值供 dcpctl 计算等待期限。管理员按运行环境调整服务 drop-in 的 TimeoutStopSec 和 Environment=DCP_SYSTEMD_STOP_TIMEOUT_SEC，并确保外层期限覆盖内部排空。模板仅分发，本任务不写入或启用系统服务。

插件实例使用 `platform_endpoint` 连接节点。FastAcoustic 在代码中
固定公开 `solve_prepared_field` 和单求解并发，输入为已准备物理 JSON，不配置环境数据集。
它的实例 YAML 配置身份、三个 endpoint、求解线程、载荷/日志/快照路径，快照路径使用
`snapshot_directory`；内部额度和期限由代码维护。
公共路径相对安装根；快照目录按实例配置与启动工作目录解析，默认值见声学插件 README。

Platform 实例 YAML 只配置角色、地址、名称、HTTP 端口、数据/日志路径及插件 endpoint 主机允许列表。
跨插件 Internal 调用使用 `task_dependencies` 明确授权；任务容量、RPC/接收/停止期限、清理周期和留存策略
由代码维护，不提供部署配置覆盖。Model 保留 `model_dir`、`plugin_id`、`enabled_operations` 和
环境并发上限 `max_running`，后者不得超过模型包发布合同；发布合同的输入、结果与排队容量仍来自模型包。
