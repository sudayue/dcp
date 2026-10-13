# src — DCP 源码装配入口

| 模块 | 职责 |
|---|---|
| contracts | 跨 Platform/插件的执行、发布、任务绑定、结果和回执值合同 |
| platform | Job/任务树、节点、本机执行、HTTP、运维投影及进程装配 |
| plugins/framework | 作者接口、Compute/Workflow 执行、平台注册与插件进程装配 |
| plugins/acoustic、plugins/model | 两个正式独立插件进程及具体实现接入 |
| modules/environment、modules/acoustic | 各自 include 公开值/计算，私有 src 环境读取和声学物理准备/求解/场运算；独立 protocol 编码 |
| infra/payload、infra/storage | 本地正文所有权、增量完整接收、文件事务及读取租约 |
| transport | 共同执行 codec 与任务通信账本 |
| infra | 配置、日志、身份和网络基础工具 |

公共 Proto 属于 contracts/protocol，平台内部 Proto 归所属业务，声学 Proto 属于 modules/acoustic/protocol；共用生成规则，各文件只生成一次。
配置顺序为 infra、contracts、transport、modules、plugins、platform。公共及内部 RPC 使用 v10，声学业务 protobuf 保持 v1。
插件主动登记并续租，节点 WorkerProbe 保留；插件反向探测与独立探针程序已移除。目录按业务组织；值规则、同步状态、
协议和装配通过独立目标及显式文件职责清单隔离，详情见 [系统架构](../docs/architecture.md)。
完整声学计划、工况、环境选择和结果槽位属于 plugins/acoustic 私有业务，不进入数值公开入口。
