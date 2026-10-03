# 组件安装与进程控制

部署入口用于已经解包的组件，不扫描或自动下载算法。

- install.sh --prefix <完整安装根>：验证 package.json、目标架构、摘要与文件边界后安装。
- uninstall.sh <组件>：仅处理本组件未修改且无其他所有者的资产，保留配置、数据库和用户数据。
- component_manager.py：文件清单、共享资产、配置 .new、安装回滚与内置发布登记事务。
- plugin_registry.py / register-plugin.py：schema 6 显式不可变发布登记，不整体覆盖静态库。
- migrate-plugin-db.py：旧库按明确映射在副本迁移；启动/安装不自动迁移生产库。
- dcpctl / process_control.py：从组件清单定位程序，按唯一实例 YAML 启停/检查；PID、启动时间和 executable 一起校验。

~~~bash
./install.sh --prefix /opt/dcp
/opt/dcp/bin/dcpctl start standalone
/opt/dcp/bin/dcpctl start plugin acoustic_tl_node01
/opt/dcp/bin/dcpctl status all --format=json
/opt/dcp/bin/dcpctl stop plugin acoustic_tl_node01
/opt/dcp/uninstall.sh acoustic_tl
~~~

插件类型由实际可执行程序可见；运维实例名在 conf/plugins 中全局唯一，不参与业务路由。
只读投影不改变调度，在线发布不等于本机 PID 正在运行；实际 Probe 显示插件计数与实例身份。
模型 import 保留原包内容与 model_info.json，动态库 ABI 检查交给 dcp_model。
包内 systemd 模板不会被自动写入系统或启用；dcp-plugin@ 在前台 exec 具体进程。
完整配置、组件升级、摘要冲突及运维命令见 [reference.md](../../docs/reference.md)。

## 安装事务与进程记录

ComponentInstallation 在原组件管理工具内拥有安装计划、数据库事务和文件备份，文件与清单写入或数据库提交失败均回滚；临时 `.pending` 文件同时清理。配置 `.new`、共享资产归属及管理员配置保留规则不变。

ProcessRecord 由安装和进程控制工具共用。安装检查同一次进程是否仍存活，控制信号还要求实际程序路径匹配。ManagedProcess 负责启停、状态查询和纳管失败回收；常规停止仅发 SIGTERM，强制回收仅针对本次创建但尚未纳管的子进程，迟到停止不删除新一代记录。打包检查以具名 ELF 检查结果汇总架构、相对 RPATH 与运行库要求。
