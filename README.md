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

### 架构支持

- **x86_64**：完全支持
- **aarch64 / ARM64**：支持（ZHC 插件预编译库为 ARM64 架构，详见 [docker/README.md](docker/README.md)）

## 构建方式

项目使用 **third_party** 目录提供预编译依赖进行构建。

### 前置条件

1. 安装 CMake (>= 3.16)、Ninja、GCC/G++
2. 确保 `third_party/` 目录包含所需依赖（详见 third_party/README.md）

### 构建

```bash
# Debug 构建（默认）
./bin/build.sh debug

# Release 构建
./bin/build.sh release

# 清理
./bin/build.sh clean
```

### 手动构建

```bash
cmake -S . -B build/debug -G Ninja -DCMAKE_BUILD_TYPE=Debug -DBUILD_TESTING=ON
cmake --build build/debug -j"$(nproc)"
```

## 快速运行

### 启动 Master

```bash
./build/debug/src/master/dcp_master
```

### 启动 Worker

```bash
./build/debug/src/worker/dcp_worker \
  --master_endpoint=127.0.0.1:8710 \
  --worker_endpoint=127.0.0.1:8720 \
  --plugin_dir=./build/debug/plugins
```

说明：`plugin_dir` 指向插件包根目录；Bellhop 插件生成到 `build/debug/plugins/bellhop/`。

### HTTP 端到端测试

```bash
./bin/run_tests.sh debug --suite http-e2e
```

### 打包

```bash
./bin/package.sh debug
```

## 目录结构

```text
dcp/
├── bin/                    # 构建、打包、测试脚本
├── cmake/                  # CMake 模块
├── config/                 # Master / Worker 配置
├── docs/                   # 架构、开发、使用文档
├── plugins/                # 算法插件源码（如 plugins/bellhop）
├── src/
│   ├── common/             # 公共库 dcp_common
│   ├── master/
│   ├── worker/
│   └── algorithm/
├── test/                   # 测试代码
└── third_party/            # 预编译依赖
```

## 核心文档

- [当前项目使用手册](docs/user-guide.md)
- [当前系统架构](docs/architecture.md)
- [插件开发说明](docs/plugin-architecture.md)
- [开发者指南](docs/developer-guide.md)
- [测试说明](test/README.md)
