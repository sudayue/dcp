# DCP — Distributed Compute Platform

基于 brpc 的分布式计算调度平台，支持 **Master + Worker + Plugin Process** 三层分布式架构
和 **Standalone** 单机模式。算法通过插件包（源码编译或 ZIP 包）接入，
支持 dlopen 进程内加载和 PluginHost 外部进程两种执行方式。

## 当前架构

```text
Client --HTTP--> Master --brpc--> Worker --brpc--> Plugin Process   (分布式)
Client --HTTP--> Standalone --brpc--> PluginHost                   (单机/Docker)
```

### 三种部署模式

| 模式 | 进程数 | 适用场景 |
|------|--------|----------|
| **分布式** | Master + Worker + PluginHost (3+) | 生产环境，横向扩展 |
| **单机（Standalone）** | Standalone + PluginHost (1+) | 开发测试、轻量部署 |
| **Docker 多容器** | Standalone 容器 + N 个插件容器 | 容器化部署，插件独立扩缩 |

### 平台支持

- **x86_64**：完全支持
- **aarch64 / ARM64**：支持（含预编译插件库，详见 [docker/README.md](docker/README.md)）

## 构建

### 前置条件

- CMake >= 3.16、Ninja、GCC/G++ (>= 9，推荐 13)
- Conan 2（`pip install conan`）—— 依赖由 Conan 统一管理，`scripts/build.sh` 自动执行 `conan install`

### 构建命令

```bash
# Debug 构建（默认，含测试）
./scripts/build.sh debug

# Release 构建
./scripts/build.sh release

# 指定插件（不指定则仅编译框架，不编译算法插件）
cmake -S . -B build/debug -G Ninja -DCMAKE_BUILD_TYPE=Debug \
  -DDCP_PLUGIN_DIRECTORIES="plugins/demo_model;plugins/bellhop"

# 清理
./scripts/build.sh clean
```

### 构建产物

| 路径 | 说明 |
|------|------|
| `build/debug/src/master/dcp_master` | Master 可执行文件 |
| `build/debug/src/worker/dcp_worker` | Worker 可执行文件 |
| `build/debug/src/standalone/dcp_standalone` | Standalone 可执行文件 |
| `build/debug/plugin_host/dcp_plugin_host` | 框架插件宿主进程 |
| `build/debug/src/plugins/ModelManager/dcp_model_manager` | ZIP 算法包宿主（直接 dlopen，不经 IPlugin） |
| `build/debug/plugins/<name>/` | 已编译的插件目录 |

## 快速运行

### 单机模式（Standalone）

```bash
# 1. 构建（含 demo_model 插件）
cmake -S . -B build/debug -G Ninja -DCMAKE_BUILD_TYPE=Debug \
  -DDCP_PLUGIN_DIRECTORIES="plugins/demo_model"
cmake --build build/debug -j"$(nproc)"

# 2. 启动 Standalone（从项目根目录）
./build/debug/src/standalone/dcp_standalone --config=config/dcp.yaml

# 3. 验证
curl http://127.0.0.1:8710/api/dcp/v1/algorithms
curl http://127.0.0.1:8710/api/dcp/v1/models
```

### 分布式模式

```bash
# 终端 1：启动 Master
./build/debug/src/master/dcp_master --config=config/dcp.yaml

# 终端 2：启动 Worker（需要插件已构建）
./build/debug/src/worker/dcp_worker --config=config/dcp.yaml

# 验证
curl http://127.0.0.1:8710/api/dcp/v1/algorithms
```

### Docker 部署

```bash
# 单容器模式
./docker/scripts/build_base_image.sh
./docker/scripts/build.sh
docker run -d --network host --name dcp-standalone dcp-standalone:latest

# 多容器模式（含插件容器）
./docker/scripts/build-from-zips.sh
docker-compose up -d
```

详见 [docker/README.md](docker/README.md)。

## 测试

```bash
# 运行全部测试
./scripts/run_tests.sh debug

# 按模块运行
./scripts/run_tests.sh --suite common       # dcp_common 测试
./scripts/run_tests.sh --suite master       # dcp_master 测试
./scripts/run_tests.sh --suite worker       # dcp_worker 测试
./scripts/run_tests.sh --suite plugin       # 插件相关测试
./scripts/run_tests.sh --suite http-e2e     # HTTP 端到端测试

# 按正则匹配
./scripts/run_tests.sh --regex '^dcp_master_.*'

# 仅列出匹配的测试
./scripts/run_tests.sh --suite master --list
```

## 打包

```bash
# 分布式发布包
./scripts/build/package.sh distributed release

# 单机发布包
./scripts/build/package.sh standalone release
```

## 目录结构

```text
dcp/
├── scripts/               # 构建、测试、部署脚本
├── cmake/                  # CMake 模块（依赖配置、插件辅助函数）
├── config/                 # 配置文件模板（dcp.yaml、workers.list）
├── docker/                 # Docker 部署（Dockerfiles、脚本、离线镜像）
│   ├── Dockerfile.build-base
│   ├── Dockerfile.standalone
│   ├── Dockerfile.plugin
│   ├── docker-compose.standalone.yml
│   ├── scripts/            # Docker 构建/部署脚本
│   └── images/             # 离线镜像包（amd64/arm64）
├── docs/                   # 架构、开发、使用文档
├── plugins/                # 算法插件（bellhop、demo_model 等）
├── scripts/                # 安装、打包、启停脚本
├── src/
│   ├── common/             # dcp_common 公共库（Proto、插件运行时、配置）
│   ├── master/             # dcp_master Master 服务
│   ├── worker/             # dcp_worker Worker 服务
│   └── standalone/         # dcp_standalone 单机模式
├── test/                   # 测试代码和脚本
├── conanfile.py            # Conan 2 依赖声明
└── conan/                  # Conan 资产（profiles + 自建 recipes）
    ├── profiles/           # Conan profile（amd64/aarch64）
    └── recipes/            # 自建 Conan recipe（brpc）
```

## 核心文档

| 文档 | 说明 |
|------|------|
| [使用手册](docs/user-guide.md) | 用户操作指南 |
| [系统架构](docs/architecture.md) | 整体架构设计 |
| [源码模块](docs/source-modules.md) | 各模块详细说明 |
| [开发者指南](docs/developer-guide.md) | 开发规范与新增算法 |
| [配置参考](docs/config-reference.md) | 配置文件完整说明 |
| [插件 API](docs/plugin-dynamic-api.md) | 插件动态加载 API |
| [dlopen 诊断](docs/dylib-loader.md) | ModelLoader 中内联的 dlopen 封装与 SIGILL 崩溃诊断 |
| [Worker 模块](src/worker/README.md) | Worker 服务详细说明 |
| [Master 模块](src/master/README.md) | Master 服务详细说明 |
| [Standalone 模块](src/standalone/README.md) | Standalone 模式说明 |
| [Docker 部署](docker/README.md) | Docker 部署完整指南 |
| [Docker 安装](docker/INSTALL.txt) | 分发包安装步骤 |
| [测试说明](test/README.md) | 测试用例与运行方式 |
