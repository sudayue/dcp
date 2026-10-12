# src — DCP 源码装配入口

| 模块 | 职责 |
|---|---|
| contracts | 跨 Platform/插件的执行、发布、任务绑定、结果和回执值合同 |
| platform | Job/任务树、节点、本机执行、HTTP、运维投影及进程装配 |
| plugins/framework | 作者接口、Compute/Workflow 执行、平台注册与插件进程装配 |
| plugins/acoustic、plugins/model | 两个正式独立插件进程及具体实现接入 |
| modules/environment、modules/acoustic | 环境读取、声学合同、准备、合成、编解码与数值求解 |
| payload | 本地载荷所有权、文件缓存、增量写入及完整接收 |
| transport | 共同执行 codec 与任务通信账本 |
| infra | 配置、日志、身份和网络基础工具 |
| tools/plugin_probe | 只读插件实例探针 |

公共 Proto 属于 contracts/protocol，平台内部 Proto 归所属业务，声学 Proto 属于 modules/acoustic/protocol；共用生成规则，各文件只生成一次。
配置顺序为 infra、contracts、payload、transport、modules、plugins、platform、tools。目录按业务组织；值规则、同步状态、
协议和装配通过独立目标及显式文件职责清单隔离，详情见 [系统架构](../docs/architecture.md)。
