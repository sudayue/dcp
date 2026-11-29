# src — DCP 源码装配入口

| 模块 | 职责 |
|---|---|
| contracts | 跨 Platform/插件的执行、发布、任务绑定、结果和回执值合同 |
| platform | Job/任务树、节点、本机执行、HTTP、运维投影及进程装配 |
| plugins/framework | 作者接口、统一执行及子调用、平台注册与插件进程装配 |
| ../plugins/acoustic/src、../plugins/model/src | 正式独立插件进程及具体实现接入 |
| ../plugins/acoustic/algorithm | FastAcoustic 物理求解原核，仅由声学插件目标接入 |
| infra/payload、infra/storage | 本地正文所有权、增量完整接收、文件事务及读取租约 |
| transport | 共同执行 codec 与任务通信账本 |
| infra | 配置、日志、身份和网络基础工具 |

公共 Proto 属于 contracts/protocol，平台内部 Proto 归所属业务 protocol 子目录；共用生成规则，各文件只生成一次。
核心配置顺序为 infra、contracts、transport、plugins/framework、platform，随后显式装配所选独立插件。公共及内部 RPC 共用单一接入版本定义；声学业务由 FastAcoustic 自己校验并直接交付原始结果。
插件主动登记并续租，节点 WorkerProbe 保留；插件反向探测与独立探针程序已移除。目录按业务组织；值规则、同步状态、
协议和装配通过独立目标及显式文件职责清单隔离，详情见 [系统架构](../docs/architecture.md)。
声学工况、环境准备和数值结果属于 FastAcoustic 私有业务，不进入平台公共合同。
