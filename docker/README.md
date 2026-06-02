# DCP Standalone Docker 部署

---

## 快速开始（有网环境）

```bash
# 1. 构建
./docker/build.sh

# 2. 运行
./docker/install.sh --from-image dcp-standalone:latest --start

# 3. 验证
curl http://localhost:8710/status
```

---

## 脚本说明

| 脚本 | 功能 |
|------|------|
| `build.sh` | 统一构建（自动适配 amd64/arm64，离线自动加载基础镜像） |
| `package.sh` | 导出镜像为可分发的 tar.gz 包 |
| `install.sh` | 从分发包或本地镜像一键安装部署 |
| `build_standalone_arm64.sh` | arm64 专用构建（与 build.sh 等价，保留兼容） |

---

## build.sh — 构建镜像

```bash
# 默认构建
./docker/build.sh

# 指定标签
./docker/build.sh --tag dcp-standalone:v1.0.0

# 全量重新构建（忽略缓存）
./docker/build.sh --no-cache
```

自动检测当前架构（x86_64 → amd64，aarch64 → arm64）。离线环境自动从 `docker/ubuntu-20.04-*.tar.gz` 加载基础镜像。

---

## package.sh — 导出分发包

```bash
# 默认导出
./docker/package.sh

# 指定镜像和输出名
./docker/package.sh --tag dcp-standalone:v1.0.0 --output dcp-standalone-arm64.tar.gz

# 同时打包配置文件
./docker/package.sh --with-config
```

生成的分发包 `dist/dcp-standalone-docker-<version>-<arch>.tar.gz` 包含：

```
├── dcp-standalone.tar.gz          # Docker 镜像
├── docker-compose.standalone.yml  # Compose 配置
├── DEPLOY.md                      # 部署说明
├── INSTALL.txt                    # 安装指引
└── install.sh                     # 一键安装脚本
```

---

## install.sh — 安装部署

```bash
# 方式 1：从分发包安装并启动
./docker/install.sh dist/dcp-standalone-docker-1.0.0-amd64.tar.gz --start

# 方式 2：从本地已构建镜像安装
./docker/install.sh --from-image dcp-standalone:latest --start

# 指定端口和数据目录
./docker/install.sh --from-image dcp-standalone:latest --port 8080 --data-dir /data/dcp --start

# 只安装不启动（手动启动）
./docker/install.sh --from-image dcp-standalone:latest
```

安装后数据目录结构（默认 `/opt/dcp`）：
```
/opt/dcp/
├── conf/dcp.yaml    # 配置文件
├── plugins/         # 插件目录
└── logs/            # 日志输出
```

---

## 离线环境部署流程

### 完整流程

```bash
# 1. 在有网机器上构建
./docker/build.sh --tag dcp-standalone:v1.0.0

# 2. 导出分发包
./docker/package.sh --tag dcp-standalone:v1.0.0 --with-config

# 3. 将 dist/*.tar.gz 拷贝到离线机器

# 4. 在离线机器上安装
./docker/install.sh dist/dcp-standalone-docker-1.0.0-amd64.tar.gz --start
```

### arm64 离线构建

```bash
# 如果离线机器需要自己构建（而非使用预构建分发包）：
# 1. 加载基础镜像
gunzip -c docker/ubuntu-20.04-arm64.tar.gz | docker load

# 2. 构建
./docker/build_standalone_arm64.sh
```

---

## Docker Compose 部署

```bash
docker-compose -f docker/docker-compose.standalone.yml up -d
docker-compose -f docker/docker-compose.standalone.yml logs -f
docker-compose -f docker/docker-compose.standalone.yml down
```

---

## 手动运行

```bash
docker run -d --name dcp-standalone \
  -p 8710:8710 \
  -v /path/to/dcp.yaml:/opt/dcp/conf/dcp.yaml:ro \
  -v /path/to/plugins:/opt/dcp/plugins:ro \
  -v dcp-logs:/opt/dcp/logs \
  dcp-standalone:latest
```

---

## 镜像结构

```
/opt/dcp/
├── bin/dcp_standalone           # 主程序
├── lib/                         # 共享库依赖
│   ├── libbrpc.so
│   ├── libssl.so.3 / libcrypto.so.3
│   ├── libprotobuf.so.32
│   ├── libyaml-cpp.so.0.8
│   └── libdcp_generic_plugin.so
├── conf/dcp.yaml                # 默认配置
├── plugins/<name>/              # 插件目录
└── logs/                        # 日志输出（VOLUME）
```

---

## Dockerfile 构建阶段

三阶段，全部基于 `ubuntu:20.04`：

| 阶段 | 说明 |
|------|------|
| deps-builder | 从源码编译 OpenSSL 3.0.13、Protobuf 3.21.12、yaml-cpp 0.8.0、brpc 1.16.0 |
| dcp-builder | 编译 DCP Standalone，收集运行时依赖，打包到 /opt/dcp |
| runtime | 最小运行时镜像（ca-certificates + libgflags/leveldb/zlib 运行时 + DCP 文件） |

依赖处理：
- **OpenSSL**：Ubuntu 20.04 仅提供 1.1.1，DCP 依赖 3.0.x → 从源码编译
- **Protobuf**：系统版本 3.6.1 过旧 → 从源码编译 3.21.12
- **yaml-cpp**：系统版本 0.6.2 过旧 → 从源码编译 0.8.0
- **brpc**：无系统包 → 从源码编译 1.16.0
- **gflags / leveldb / zlib**：apt 版本满足要求，运行时安装

---

## 多架构

| 架构 | 平台标识 | 基础镜像包 |
|------|---------|-----------|
| x86_64 | `linux/amd64` | `ubuntu-20.04-amd64.tar.gz` |
| ARM64 | `linux/arm64` | `ubuntu-20.04-arm64.tar.gz` |

Dockerfile 适配两架构，`build.sh` 自动检测无需手动指定。

---

## 目录说明

```
docker/
├── build.sh                          # 统一构建脚本（自动适配架构）
├── package.sh                        # 镜像分发包导出
├── install.sh                        # 一键安装部署
├── Dockerfile.standalone             # Standalone 多架构 Dockerfile
├── Dockerfile.ubuntu2404-aarch64    # ARM64 编译环境（旧，保留参考）
├── docker-compose.standalone.yml     # Docker Compose 示例
├── build_standalone_arm64.sh         # arm64 构建（兼容入口）
├── setup_third_party_deps.sh         # 依赖填充（Standalone 用）
├── setup_aarch64_deps.sh             # 依赖填充（ARM64 编译环境用）
├── ubuntu-20.04-amd64.tar.gz         # 离线基础镜像 (amd64)
├── ubuntu-20.04-arm64.tar.gz         # 离线基础镜像 (arm64)
└── README.md

third_party/src/                      # 所有依赖源码包（7 个）
```

---

# ARM64 离线编译环境（旧方式，保留参考）

## 方式 A：宿主机源码编译

**材料：** `third_party/src/`（7 个依赖源码）

**前置：** 系统需预装 g++、make、cmake（`sudo apt install build-essential cmake`）

```bash
./scripts/build_offline_arm64.sh
```

## 方式 B：Docker 镜像编译

**1. 构建镜像：**
```bash
docker build -t dcp-build-ubuntu2404-aarch64:latest \
  -f docker/Dockerfile.ubuntu2404-aarch64 .
```

**2. 编译 DCP：**
```bash
docker run --rm -v "$(pwd):/workspace" dcp-build-ubuntu2404-aarch64:latest
```
