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
├── Dockerfile.ubuntu2404-aarch64   # 镜像定义（多阶段构建）
├── setup_aarch64_deps.sh           # 容器内填充 third_party 脚本
├── brpc-1.16.0.tar.gz              # brpc 源码（离线编译用）
├── ubuntu-base-arm64.tar.gz         # Ubuntu 24.04 ARM64 rootfs
├── dcp-build-arm64.tar.gz           # 预构建编译镜像（需自行生成）
└── README.md

scripts/
├── build_offline_arm64.sh          # 离线全源码编译脚本
└── populate_aarch64_deps.sh        # 从镜像提取依赖到宿主机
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
