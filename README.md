# DCP - Distributed Compute Platform

基于 brpc 的分布式计算平台，当前采用 `Master + Worker + Plugin Process` 架构。  
Master 负责接收 HTTP 请求和调度作业，Worker 负责执行与结果回传，算法插件以独立 brpc 进程形式运行，由 Worker 在本机拉起并调用。

## 当前架构

```text
Client --HTTP--> Master --brpc--> Worker --brpc--> Plugin Process
```

- Master: 作业接收、状态管理、Worker 路由
- Worker: 插件包发现、插件进程管理、任务转发
- Plugin Process: 独立算法进程，当前提供 Bellhop 插件

## 快速开始

### 1. 构建

```bash
./bin/verify_third_party.sh
./bin/build.sh debug
```

### 2. 启动 Master

```bash
./build/debug/src/master/dcp_master
```

### 3. 启动 Worker

```bash
./build/debug/src/worker/dcp_worker \
  --master_endpoint=127.0.0.1:8710 \
  --worker_endpoint=127.0.0.1:8720 \
  --plugin_dir=./build/debug/plugins
```

说明：

- `plugin_dir` 指向插件包根目录
- 当前 Bellhop 插件包会生成到 `build/debug/plugins/bellhop/`

### 4. 运行真实 HTTP 端到端测试

```bash
./bin/run_tests.sh debug --suite http-e2e
```

### 5. 打包与本地安装

```bash
./bin/package.sh debug
./scripts/release/deploy.sh ./dist/dcp-1.0.0-debug-$(uname -m).tar.gz
./.runtime/deploy/current/scripts/deploy/start_cluster.sh
```

## 目录结构

```text
dcp/
├── bin/                    # 构建、打包、测试脚本
├── config/                 # Master / Worker 配置
├── docs/                   # 架构、开发、使用文档
├── src/
│   ├── common/             # 公共 proto、插件运行时、模型
│   ├── master/             # Master 服务
│   ├── worker/             # Worker 服务
│   ├── plugins/            # 插件源码
│   └── algorithm/          # Bellhop 核心算法库
├── test/                   # 单元、集成、系统测试
└── third_party/            # 三方依赖
```

## 核心文档

- [当前项目使用手册](docs/user-guide.md)
- [当前系统架构](docs/architecture.md)
- [插件开发说明](docs/plugin-architecture.md)
- [开发者指南](docs/developer-guide.md)
- [测试说明](test/README.md)
