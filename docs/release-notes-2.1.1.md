# DCP 2.1.1 发布说明

## 概要

V1.2 整改版本：协议清理、架构边界固化、部署自动化。

## 主要变更

- Proto 旧字段全部 reserved，禁止复用
- PluginInstanceSnapshot.advertised_endpoint 原位改名为 rpc_endpoint（字段号 8 不变）
- operation_status.proto / plugin_descriptor.proto 迁移至 Protocol/Common/
- Worker 不再链接 SQLite
- dcpctl 薄化为纯 Bash 包装器
- 新增 systemd 部署单元
- 删除 Shell 中的 Plugin 包解析和动态端口分配
- VERSION 文件统一管理版本号
- SDK 安装白名单固化

## 兼容性

- Wire 协议保持兼容（字段号不变）
- Proto JSON 字段名变化：advertisedEndpoint → rpcEndpoint
- 配置文件路径不变

## 验收

- F00–F12 全部 ACCEPTED
- Debug/Release 构建通过
- 45/48 测试通过（3 个预存环境失败与本次整改无关）
- 旧禁止路径已全部删除
- target 依赖方向检查通过
- scope 白名单检查通过
