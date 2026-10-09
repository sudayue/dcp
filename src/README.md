# src — DCP 源码装配入口

| 模块 | 职责 |
|---|---|
| contracts | 跨 Platform/插件的执行、发布、scope、结果与数据引用值合同 |
| platform | Job/任务树、节点、本机执行、HTTP、运维投影及进程装配 |
| plugins/framework | 作者接口、Compute/Workflow 执行、平台注册与插件进程装配 |
| plugins/acoustic、plugins/model | 两个正式独立插件进程及具体实现接入 |
| modules/environment、modules/acoustic | 环境读取、声学合同、准备、合成、编解码与数值求解 |
| infra | 协议通信、数据存储/传输、配置、日志、身份、网络和 JSON 工具 |
| tools/plugin_probe | 只读插件实例探针 |

通用 Proto 属于 infra/protocol，声学 Proto 属于 modules/acoustic/protocol；共用生成规则，各文件只生成一次。
配置顺序为 contracts、infra、modules、plugins、platform、tools。目录按业务组织；值规则、同步状态、
协议和装配通过独立目标及显式文件职责清单隔离，详情见 [系统架构](../docs/architecture.md)。
