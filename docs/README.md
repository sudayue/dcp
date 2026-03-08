# DCP 文档

DCP（Distributed Compute Platform）是基于 brpc 的分布式计算平台文档索引。

## 文档导航

| 文档 | 说明 |
|------|------|
| [architecture.md](architecture.md) | 系统架构设计文档 |
| [user-guide.md](user-guide.md) | 用户使用指南 |
| [developer-guide.md](developer-guide.md) | 开发者指南 |

## 历史记录

- [history/development-history.md](history/development-history.md) - 开发历史归档

## 快速开始

```bash
# 编译项目
cd dcp && ./bin/build.sh debug

# 启动 Manager
./build/debug/src/manager/dcp_manager

# 启动 Worker
./build/debug/src/worker/dcp_worker
```

## 项目结构

```
dcp/
├── src/
│   ├── manager/     # Manager 服务
│   ├── worker/      # Worker 服务
│   ├── common/      # 公共模块
│   └── algorithm/   # Bellhop 算法
├── test/            # 测试代码
├── config/          # 配置文件
├── docs/            # 文档
├── scripts/         # 工具脚本
└── bin/             # 构建脚本
```
