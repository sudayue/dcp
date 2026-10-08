# src — 源码装配入口

| 目录 | 职责 |
|---|---|
| platform/common | 通用执行合同、插件描述、协议、配置、日志、身份和网络工具 |
| platform/core / runtime / rpc / app | Job、任务树、节点和执行能力；唯一 Platform 组合根 |
| platform/plugin | 通用执行器、Runtime、RPC、身份解析和 PluginHostApp |
| modules/environment | NetCDF 局部读取、显式布局、采样与文件身份 |
| modules/acoustic | 断面有效输入合同、内存求解和数值后处理 |
| plugins/Builtin/acoustic | 完整声学Workflow与内部断面Compute |
| plugins/External/Model | 原 Model 包格式和动态库 ABI 的接入进程 |

业务纯值与准备分别位于 modules/acoustic/Contract 和 modules/acoustic/Preparation。业务codec位于 platform/common/Protocol/Acoustic；客户端通过HTTP与公开protobuf接入，平台和通用框架不链接声场/环境业务。
源码层次和生命周期见 [系统架构](../docs/architecture.md)。
