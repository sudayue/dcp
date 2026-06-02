# DCP Docker 部署

---

## Standalone 模式 Docker 部署

### 快速开始

```bash
# 1. 构建镜像
docker build -t dcp-standalone:latest -f docker/Dockerfile.standalone .

# 2. 运行容器
docker run --rm -p 8710:8710 dcp-standalone:latest

# 3. 验证
curl http://localhost:8710/status
```

### 后台运行（带配置和插件挂载）

```bash
docker run -d --name dcp-standalone \
  -p 8710:8710 \
  -v "$(pwd)/config/dcp.yaml:/opt/dcp/conf/dcp.yaml:ro" \
  -v "$(pwd)/plugins:/opt/dcp/plugins:ro" \
  -v dcp-logs:/opt/dcp/logs \
  dcp-standalone:latest
```

### 使用 Docker Compose

```bash
docker-compose -f docker/docker-compose.standalone.yml up -d
docker-compose -f docker/docker-compose.standalone.yml logs -f
docker-compose -f docker/docker-compose.standalone.yml down
```

### 镜像结构

```
/opt/dcp/
├── bin/
│   └── dcp_standalone        # 主程序
├── lib/
│   ├── libdcp_generic_plugin.so
│   ├── libbrpc.so
│   ├── libssl.so / libcrypto.so
│   └── ...                    # 其他共享库依赖
├── conf/
│   └── dcp.yaml               # 默认配置
├── plugins/                   # 插件目录
│   └── <name>/
│       ├── plugin.yaml
│       └── lib/*.so
└── logs/                      # 日志输出（VOLUME）
```

### 自定义配置

通过挂载外部配置文件覆盖默认配置：

```bash
docker run -v /path/to/dcp.yaml:/opt/dcp/conf/dcp.yaml:ro ... dcp-standalone:latest
```

### 多架构支持

镜像支持 `linux/amd64`（x86_64）和 `linux/arm64`（ARM64）两种架构。

**单架构构建**（在目标机器上直接构建）：
```bash
docker build -t dcp-standalone:latest -f docker/Dockerfile.standalone .
```

**多架构构建**（docker buildx + QEMU 模拟）：
```bash
# 设置 buildx
docker buildx create --use --name multiarch --driver docker-container

# 安装 QEMU 模拟器（x86_64 机器上构建 arm64 镜像时需要）
docker run --privileged --rm tonistiigi/binfmt --install all

# 构建多架构镜像并推送
docker buildx build --platform linux/amd64,linux/arm64 \
  -t your-registry/dcp-standalone:1.0.0 \
  -f docker/Dockerfile.standalone \
  --push .
```

### CI/CD 多架构发布（GitHub Actions 示例）

```yaml
jobs:
  build:
    strategy:
      matrix:
        arch: [amd64, arm64]
    runs-on: ubuntu-latest
    steps:
      - uses: actions/checkout@v4
      - uses: docker/setup-qemu-action@v3
      - uses: docker/setup-buildx-action@v3
      - uses: docker/build-push-action@v5
        with:
          context: .
          file: docker/Dockerfile.standalone
          platforms: linux/${{ matrix.arch }}
          tags: dcp-standalone:${{ github.ref_name }}-${{ matrix.arch }}
          push: true
```

### Dockerfile 构建阶段

三阶段构建，全部基于 `ubuntu:20.04`：

| 阶段 | 说明 |
|------|------|
| deps-builder | 从源码编译 OpenSSL 3.0.13、Protobuf 3.21.12、yaml-cpp 0.8.0、brpc 1.16.0 |
| dcp-builder | 编译 DCP Standalone，收集运行时依赖，打包到 /opt/dcp |
| runtime | 最小运行时镜像（ca-certificates + DCP 运行时文件） |

依赖处理：
- **OpenSSL**：Ubuntu 20.04 仅提供 1.1.1，DCP 依赖 3.0.x → 从源码编译
- **Protobuf**：系统版本 3.6.1 过旧 → 从源码编译 3.21.12
- **yaml-cpp**：系统版本 0.6.2 过旧 → 从源码编译 0.8.0
- **brpc**：无系统包 → 从源码编译 1.16.0
- **gflags / leveldb / zlib**：apt 版本满足要求，直接安装

---

# ARM64 离线编译环境使用说明

## 方式 A：宿主机源码编译

**材料：** `third_party/src/`（6 个依赖源码）+ `docker/brpc-1.16.0.tar.gz`

**前置：** 系统需预装 g++、make、cmake（`sudo apt install build-essential cmake`，无网络可用 Ubuntu ISO 做本地源）

**一键编译：**
```bash
./scripts/build_offline_arm64.sh
```
按依赖序编译 zlib → protobuf → gflags → openssl → leveldb → yaml-cpp → brpc → DCP。全部产物在 `build/release/`。

---

## 方式 B：Docker 镜像编译

**前置：** ARM64 宿主机已安装 Docker，已有 `ubuntu:24.04` ARM64 镜像。

### B1. 使用预构建镜像（推荐）

**1. 加载镜像：**
```bash
gunzip -c docker/dcp-build-arm64.tar.gz | docker load
```

**2. 编译 DCP：**
```bash
docker run --rm -v "$(pwd):/workspace" dcp-build-ubuntu2404-aarch64:latest
```

### B2. 从 Dockerfile 构建（有网络时）

**1. 构建镜像：**
```bash
docker build -t dcp-build-ubuntu2404-aarch64:latest \
  -f docker/Dockerfile.ubuntu2404-aarch64 .
```

**2. 编译 DCP：**
```bash
docker run --rm -v "$(pwd):/workspace" dcp-build-ubuntu2404-aarch64:latest
```

### B3. 离线部署流程

1. 在**有网 ARM64 机**上执行 B2 构建镜像
2. 导出：`docker save dcp-build-ubuntu2404-aarch64:latest | gzip > dcp-build-arm64.tar.gz`
3. 将 `dcp-build-arm64.tar.gz` + 项目源码 拷贝到离线机
4. 在离线机上执行 B1

---

## 目录说明

```
docker/
├── Dockerfile.standalone              # Standalone 部署镜像（多架构）
├── Dockerfile.ubuntu2404-aarch64     # ARM64 编译环境镜像
├── docker-compose.standalone.yml      # Standalone Docker Compose 示例
├── .dockerignore                      # 构建上下文忽略文件
├── setup_third_party_deps.sh          # 填充 third_party 依赖（Standalone Dockerfile 用）
├── setup_aarch64_deps.sh              # 填充 third_party 依赖（ARM64 编译环境用）
├── brpc-1.16.0.tar.gz                 # brpc 源码（离线编译用）
├── ubuntu-base-arm64.tar.gz           # Ubuntu 24.04 ARM64 rootfs
├── dcp-build-arm64.tar.gz             # 预构建编译镜像（需自行生成）
└── README.md

scripts/
├── build_offline_arm64.sh            # 离线全源码编译脚本
└── populate_aarch64_deps.sh          # 从镜像提取依赖到宿主机
```

## 注意事项

- 当前预构建镜像 brpc 为静态库版本，若编译 DCP 遇到 `undefined reference to DH_*` 错误，
  请在 ARM64 机上用 Dockerfile 重建（原生 ARM64 编译约 5 分钟）
- `ubuntu-base-arm64.tar.gz` 仅在无法拉取 `ubuntu:24.04` 时使用：
  ```bash
  docker build --platform linux/arm64 -t ubuntu:24.04 -f- ./docker <<'EOF'
  FROM scratch
  ADD ubuntu-base-arm64.tar.gz /
  CMD ["/bin/bash"]
  EOF
  ```
