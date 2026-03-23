# DCP - Distributed Compute Platform

基于 brpc 的分布式水声传播损失计算平台

## 项目概述

DCP（Distributed Compute Platform）是一个单 Master、多 Worker 架构的分布式计算框架，专注于水声传播损失（Transmission Loss, TL）计算。核心算法采用 Bellhop 高斯束追踪方法，支持大规模声场仿真任务。

### 核心功能

- **分布式计算**：支持多节点 Worker 水平扩展
- **容错机制**：支持作业级状态跟踪、Worker 心跳超时下线、自动故障隔离
- **HTTP API**：RESTful 接口便于系统集成

### 技术栈

| 组件 | 技术选型 |
|------|----------|
| RPC 框架 | brpc |
| 编程语言 | C++17 |
| 构建系统 | CMake >= 3.16 |
| 配置管理 | gflags |
| 单元测试 | gtest |
| 算法核心 | BellhopLY |

## 系统架构

```
+------------------+          +-----------------------------+
|   Job Client     | --HTTP-> |           Master           |
| (HTTP + JSON)    |          | - HTTP Gateway (8710)       |
+------------------+          | - JobRuntime                |
                              | - MasterServiceImpl         |
                              | - PluginLoader              |
                              +-------------+---------------+
                                            ^
                                            | brpc RPC
                                            v
               +---------------+  +---------------+  +---------------+
               |   Worker-1    |  |   Worker-2    |  |   Worker-N    |
               | - PluginLoader|  | - PluginLoader|  | - PluginLoader|
               | - ExecuteJob  |  | - ExecuteJob  |  | - ExecuteJob  |
               +---------------+  +---------------+  +---------------+
```

### 角色职责

- **Master**：作业接收、作业分发（Push 模式）、状态管理、HTTP 网关
- **Worker**：接收作业、Bellhop 执行、结果返回
- **协议**：北向 HTTP+JSON，南向 brpc RPC

## 快速入门

### 环境要求

- Linux 操作系统（x86_64 / aarch64）
- CMake >= 3.16
- C++17 兼容编译器（GCC 8+ / Clang 7+）
- brpc 依赖已部署至 `third_party/`

### 构建项目

```bash
# 进入项目目录
cd dcp

# 校验三方依赖
./bin/verify_third_party.sh

# Debug 构建（开发推荐）
./bin/build.sh debug

# Release 构建（生产推荐）
./bin/build.sh release

# 清理构建产物
./bin/build.sh clean
```

### 启动服务

```bash
# 终端 1：启动 Master（默认端口 8710）
./build/debug/src/master/dcp_master

# 终端 2：启动 Worker
./build/debug/src/worker/dcp_worker
```

### 提交测试任务

```bash
# 方式 1：Bash 脚本
./scripts/test_bellhop_tl.sh

# 方式 2：Python 脚本
python3 scripts/test_bellhop_tl.py
```

## API 简要说明

### 提交计算任务

```bash
POST /api/v1/jobs/submit
Content-Type: application/json

{
  "algorithm": "bellhop-tl",
  "input_payload": "{ ... }"
}
```

**响应**：
```json
{
  "code": 0,
  "message": "OK",
  "job_id": "550e8400-e29b-41d4-a716-446655440000",
  "status": "RUNNING"
}
```

### 查询作业状态

```bash
GET /api/v1/jobs/status?job_id={jobId}
```

**响应**：
```json
{
  "code": 0,
  "message": "OK",
  "job_id": "550e8400-e29b-41d4-a716-446655440000",
  "status": "RUNNING",
  "progress": 50,
  "result_ref": ""
}
```

### 错误码

| 错误码 | 含义 |
|--------|------|
| 0 | 成功 |
| 1001 | 参数无效 |
| 1002 | 资源不存在 |
| 1003 | 资源冲突 |
| 2001 | 内部错误 |
| 2002 | 服务不可用 |
| 2003 | 超时 |

## 项目结构

```
dcp/
├── bin/                    # 构建与运维脚本
│   ├── build.sh            # 统一构建入口
│   ├── verify_third_party.sh
│   ├── run_tests.sh
│   └── http_smoke.sh
├── src/
│   ├── master/            # Master 服务
│   │   ├── runtime/        # JobRuntime（统一管理Job/Worker状态）
│   │   ├── service/        # MasterServiceImpl（统一HTTP+RPC服务）
│   │   └── proto/          # HTTP 服务 proto
│   ├── worker/             # Worker 服务
│   │   ├── runtime/        # WorkerSchedulerClient
│   │   ├── service/        # WorkerServiceImpl
│   │   └── WorkerApp.h/cpp  # 应用入口
│   ├── common/             # 公共模块
│   │   ├── proto/          # protobuf 定义
│   │   ├── model/          # 数据模型
│   │   ├── plugin/         # 插件系统（DcpPluginApi.h, PluginLoader）
│   │   └── cleanup/        # 结果清理
│   └── algorithm/          # Bellhop 算法库
│       └── bellhop-ly-main/
├── plugins/                # 算法插件目录
│   └── bellhop/            # Bellhop 插件实现
├── docs/                   # 文档
│   ├── architecture.md     # 系统架构设计
│   ├── user-guide.md       # 用户使用指南
│   ├── developer-guide.md  # 开发者指南
│   └── history/            # 开发历史归档
├── test/                   # 测试用例
├── config/                 # 配置文件
│   ├── master.conf         # Master gflags 配置
│   ├── worker.conf         # Worker gflags 配置
│   └── bellhop_default.json  # Bellhop 默认参数
├── scripts/                # 工具脚本
│   ├── deploy/             # 集群部署脚本
│   └── release/            # 发布打包脚本
├── third_party/            # 三方依赖
│   ├── include/            # 头文件
│   └── lib/                # 库文件（按架构）
└── CMakeLists.txt
```

## 文档索引

| 文档 | 说明 |
|------|------|
| [系统架构设计](docs/architecture.md) | 架构、接口、数据模型、作业分发 |
| [用户使用指南](docs/user-guide.md) | 部署、配置、作业提交、排错 |
| [开发者指南](docs/developer-guide.md) | 代码规范、提交规范、测试、构建 |
| [开发历史归档](docs/history/development-history.md) | Phase 开发历程与重构记录 |
| [测试体系说明](test/README.md) | 测试目录、运行方式、覆盖率 |

## 开发状态

| Phase | 目标 | 状态 |
|-------|------|------|
| Phase1 | 工程与协议基线 | 已完成 |
| Phase2 | 最小可用闭环 | 已完成 |
| Phase3 | 调度与容错 | 已完成 |
| Phase4 | 持久化与恢复 | 已完成 |
| Phase5 | 多节点稳定与可观测 | 已完成 |
| Phase6 | 性能优化与发布 | 已完成 |

## 许可证

Apache License 2.0
