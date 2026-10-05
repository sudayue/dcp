# src — 源码装配入口

| 目录 | 职责 |
|---|---|
| platform/common | 通用执行合同、插件描述、协议、配置、日志、身份和网络工具 |
| platform/master / worker | Job 编排和实例目录/异步转发 |
| platform/plugin | 通用执行器、Runtime、RPC、身份解析和 PluginHostApp |
| platform/standalone | 组合正式 MasterApp 与 WorkerApp，仍走 localhost RPC |
| modules/environment | NetCDF 局部读取、显式布局、采样与文件身份 |
| modules/acoustic | 断面有效输入合同、内存求解和数值后处理 |
| plugins/Builtin/acoustic_tl | 框架自实现的 TL 插件进程 |
| plugins/External/Model | 原 Model 包格式和动态库 ABI 的接入进程 |
| sdk/acoustic | 面向调用方的阻塞 C++ SDK，环境准备、DCP Job 协调与汇总 |

公开头位于 include/dcp/acoustic。SectionCodec 位于 platform/common/Protocol/Acoustic，声学环境准备位于 sdk/acoustic/Preparation。SDK 不链接求解器，平台和通用框架不链接声场/环境业务。
源码层次和生命周期见 [系统架构](../docs/architecture.md)。
