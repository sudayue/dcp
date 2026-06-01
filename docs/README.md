# DCP 文档

DCP（Distributed Compute Platform）是基于 brpc 的分布式计算平台文档索引。

## 文档导航

| 文档 | 说明 |
|------|------|
| [architecture.md](architecture.md) | 系统架构设计文档 |
| [source-modules.md](source-modules.md) | `src` 源码模块与关键类（不含 algorithm） |
| [user-guide.md](user-guide.md) | 用户使用指南 |
| [developer-guide.md](developer-guide.md) | 开发者指南 |
| [plugin-architecture.md](plugin-architecture.md) | 插件架构说明（两种插件模型） |
| [plugin-dynamic-api.md](plugin-dynamic-api.md) | 插件动态加载/卸载 REST API |
| [config-reference.md](config-reference.md) | Master / Worker 配置参考 |
| [adding-dependencies.md](adding-dependencies.md) | 新增系统库 / 第三方库（Docker + CMake） |

## 历史记录

- [history/development-history.md](history/development-history.md) - 开发历史归档

## 快速开始

```bash
# 编译项目
cd dcp && ./bin/build.sh debug

# 启动 Master
./build/debug/src/master/dcp_master

# 启动 Worker
./build/debug/src/worker/dcp_worker
```

## 项目结构

```text
dcp/
├── bin/             # 构建、打包、测试脚本
├── cmake/           # CMake 模块与依赖
├── config/          # Master / Worker 配置
├── docker/          # 镜像与运行脚本
├── docs/            # 文档（本目录）
├── plugins/         # 算法插件（如 bellhop）
├── src/
│   ├── common/      # 公共模块 dcp_common
│   ├── master/      # Master 服务
│   ├── worker/      # Worker 服务
│   └── algorithm/   # 算法库 bellhop_core 等
└── test/            # 测试（见 test/README.md）
```

各 `src/*`、`plugins/`、`docker/`、`cmake/`、`bin/` 目录下另有简短 **README.md** 说明模块职责。
