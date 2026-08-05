# DCP 2.1.1 发布说明

## 概要

DCP 2.1.1 完成了分布式任务链、插件运行时、进程生命周期、Schema v4、部署编排和工程测试体系的系统性收口。

## 主要变更

- Master、Worker、Plugin 与 Standalone 职责和依赖方向固定
- Standalone 复用正式 Master/Worker RPC 链路，不再保留本地任务旁路
- Plugin 租约失效形成完整移除事务，Channel 按 endpoint 精确管理
- PluginRuntime 的运行、排队、终态数量和结果总字节全部有界
- Master、ModelHost、PluginHost 与注册会话采用可回滚、可重启的生命周期协议
- 新增公共 Endpoint 解析，统一固定监听与注册地址校验
- RuntimeDb 收口为单向运维投影，业务状态仍以内存服务为权威
- plugin.db 升级为 Schema v4，并提供明确的 v2→v3→v4 迁移链
- dcpctl、manual/systemd、安装、升级、卸载和双模式打包合同完成统一
- CTest 使用 module/layer 标签，测试入口从实际 CTest 目录动态选择
- 编译告警收口为 target 级策略，交叉编译架构以目标平台为准
- 当前架构、配置、接口、部署和模块文档与实现保持一致

## 兼容性

- 既有 protobuf 字段号保持稳定，废弃字段通过 `reserved` 防止复用
- `PluginInstanceSnapshot.advertised_endpoint` 原位更名为 `rpc_endpoint`，字段号不变
- Proto JSON 字段名由 `advertisedEndpoint` 变为 `rpcEndpoint`
- 插件静态身份以 Schema v4 `plugin` 表为准，旧 v2/v3 数据库需先迁移
- 核心进程和插件实例统一通过 `--config=<path>` 加载配置

## 验收结果

- Debug 构建：PASS
- Release 构建：PASS
- C08 Debug 全量测试：`51/51 PASS`
- C08 Release 全量测试：`51/51 PASS`
- Debug 重复执行：`51/51 PASS`
- Distributed Release 发布包：PASS
- Standalone Release 发布包：PASS
- 目标依赖方向检查：PASS
- C08 Scope：`79/79 PASS`
- C08 Tree：`457/457 PASS`

最终文档清理删除了只服务整改阶段的 checker 测试，因此后续 CTest 目录会减少 1 项；业务、集成、系统和发布测试未被删除。

## 文档收口

仓库只保留当前有效的架构、参考、部署、发布和模块文档。历史问题矩阵、阶段白名单、Tree 快照、临时进度文件和旧设计方案已从工作树删除，完整过程仍可通过 Git 历史追溯。
