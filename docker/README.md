# DCP Standalone Docker 部署

---

## 快速开始（有网环境）

```bash
# 1. 构建基础镜像（一次性）
./docker/build_base_image.sh

# 2. 构建 DCP 镜像
./docker/build.sh

# 3. 运行（需 sudo 创建目录和软链）
sudo ./docker/install.sh --from-image dcp-standalone:latest --start

# 4. 验证
dcp-ctl status
curl http://localhost:8710/status
```

---

## 脚本说明

| 脚本 | 功能 |
|------|------|
| `build_base_image.sh` | 构建 + 导出 `dcp-build-base:20.04-<arch>` 镜像（一次性） |
| `build.sh` | 统一构建 DCP 镜像（自动适配 amd64/arm64，离线自动加载基础镜像） |
| `package.sh` | 导出 DCP 镜像为可分发的 tar.gz 包 |
| `install.sh` | 从分发包或本地镜像一键安装部署 |
| `build_standalone_arm64.sh` | arm64 专用构建（与 build.sh 等价，保留兼容） |

---

## build_base_image.sh — 准备离线基础镜像

```bash
# 构建并导出
./docker/build_base_image.sh

# 输出文件（docker/ 目录下）：
#   dcp-build-base-20.04-amd64.tar.gz     # x86_64
#   dcp-build-base-20.04-arm64.tar.gz     # arm64
```

此镜像包含：编译工具链（g++, cmake, ninja）+ 预编译依赖（OpenSSL, Protobuf, yaml-cpp, brpc）。离线环境加载此镜像后构建 DCP 无需 apt。

> **arm64 镜像说明**：arm64 版本可在 x86_64 宿主机上通过 QEMU 交叉编译（`docker build --platform linux/arm64`），耗时约 70-80 分钟。有 arm64 原生机器时直接执行 `./docker/build_base_image.sh` 即可，约 5-10 分钟。

---

## build.sh — 构建 DCP 镜像

```bash
# 默认构建（使用 dcp-build-base:20.04-<arch>，自动检测架构）
./docker/build.sh

# 指定标签
./docker/build.sh --tag dcp-standalone:v1.0.0

# 全量重新构建
./docker/build.sh --no-cache
```

自动检测架构并加载所需基础镜像：
- `ubuntu:20.04` — 从 `docker/ubuntu-20.04-<arch>.tar.gz` 离线加载
- `dcp-build-base:20.04-<arch>` — 从 `docker/dcp-build-base-20.04-<arch>.tar.gz` 离线加载；不可用时回退 `ubuntu:20.04`（在线 apt）

---

## package.sh — 导出分发包

```bash
./docker/package.sh
./docker/package.sh --tag dcp-standalone:v1.0.0 --with-config
```

---

## install.sh — 安装部署

```bash
# 从分发包安装
./docker/install.sh dist/dcp-standalone-docker-1.0.0-amd64.tar.gz --start

# 从本地镜像安装（默认 /opt/dcp）
./docker/install.sh --from-image dcp-standalone:latest --port 8080 --start

# 自定义安装目录
./docker/install.sh --from-image dcp-standalone:latest --prefix /srv/dcp --start
```

install.sh 自动完成：
- 创建宿主机目录 `{bin,conf,plugins,plugin_zips,logs}`
- 复制默认配置文件
- 生成 `dcp-ctl` 运维脚本并软链到 `/usr/local/bin/dcp-ctl`
- 启动容器

---

## 离线环境部署

### 方式 1：离线构建（需要源码）

```bash
# 有网机器（一次性准备）：
./docker/build_base_image.sh
# → 得到 dcp-build-base-20.04-amd64.tar.gz 或 dcp-build-base-20.04-arm64.tar.gz

# 拷贝到离线机器：
#   完整源码 + third_party/src/*.tar.gz
#   docker/ubuntu-20.04-<arch>.tar.gz
#   docker/dcp-build-base-20.04-<arch>.tar.gz

# 离线机器：
gunzip -c docker/ubuntu-20.04-arm64.tar.gz | docker load
gunzip -c docker/dcp-build-base-20.04-arm64.tar.gz | docker load
./docker/build.sh
```

### 方式 2：离线安装（无需源码，仅部署）

```bash
# 有网机器：
./docker/build_base_image.sh
./docker/build.sh --tag dcp-standalone:v1.0.0
./docker/package.sh --tag dcp-standalone:v1.0.0 --with-config

# 拷贝 dist/dcp-standalone-docker-<version>-<arch>.tar.gz 到离线机器

# 离线机器：
./docker/install.sh dist/dcp-standalone-docker-1.0.0-amd64.tar.gz --start
```

---

## Dockerfile 架构

### 镜像层次

```
dcp-build-base:20.04-amd64 （预构建，一次构建多次复用）
├── 编译工具链（g++, cmake, ninja, perl）
├── OpenSSL 3.0.13 → /usr/local/openssl
├── Protobuf 3.21.12 → /usr/local
├── yaml-cpp 0.8.0   → /usr/local
└── brpc 1.16.0      → /usr/local

Dockerfile.standalone（2 阶段，零 apt）
├── Stage 1 (builder): FROM dcp-build-base:20.04-amd64
│   ├── setup_third_party_deps.sh
│   ├── bin/build.sh prod
│   └── ldd 收集 → /opt/dcp/
└── Stage 2 (runtime): FROM ubuntu:20.04
    ├── COPY --from=builder /opt/dcp
    ├── COPY --from=builder /etc/ssl/certs
    └── ENTRYPOINT
```

### 为什么 2 阶段？

- **Stage 1** 继承 `dcp-build-base`（含全部编译工具和预编译依赖），只编译 DCP 源码
- **Stage 2** 只复制运行时文件，最终镜像 ~150MB

改源码后重建，Stage 1 缓存直到 `COPY . .` 行失效，但前面的 setup 和 `COPY` 源码前的层仍命中缓存。

---

## bin/build.sh 模式

```bash
bin/build.sh debug      # Debug + 测试
bin/build.sh release    # Release + 测试
bin/build.sh prod       # Release + 无测试 + pthread（Docker 用）
bin/build.sh clean      # 清理
```

---

## 镜像结构

```
/opt/dcp/
├── bin/dcp_standalone
├── lib/
│   ├── libbrpc.so
│   ├── libssl.so.3 / libcrypto.so.3
│   ├── libprotobuf.so.32
│   ├── libyaml-cpp.so.0.8
│   └── libdcp_generic_plugin.so
├── conf/dcp.yaml           # 默认配置（可被宿主机挂载覆盖）
├── plugins/                # 默认插件（可被宿主机挂载覆盖）
├── plugin_zips/            # ZIP 插件包目录
└── logs/                   # 日志（VOLUME）
```

### 运行时挂载

| 宿主机 | 容器内 | 权限 |
|--------|--------|------|
| `<PREFIX>/conf/dcp.yaml` | `/opt/dcp/conf/dcp.yaml` | `ro` |
| `<PREFIX>/plugins` | `/opt/dcp/plugins` | `rw` |
| `<PREFIX>/plugin_zips` | `/opt/dcp/plugin_zips` | `rw` |
| `<PREFIX>/logs` | `/opt/dcp/logs` | `rw` |
| `/etc/localtime` | `/etc/localtime` | `ro` |

### 运维命令

安装后通过 `dcp-ctl`（自动软链到 `/usr/local/bin/`）管理：

```bash
dcp-ctl start           # 启动
dcp-ctl stop            # 停止
dcp-ctl restart         # 重启
dcp-ctl status          # 健康检查
dcp-ctl logs -f         # 实时日志
dcp-ctl uninstall       # 卸载（保留数据）
```

---

## 目录说明

```
docker/
├── build.sh                          # 统一构建脚本
├── package.sh                        # 镜像分发包导出
├── install.sh                        # 一键安装部署
├── build_base_image.sh               # 构建离线基础镜像
├── Dockerfile.standalone             # Standalone Dockerfile（2 阶段，零 apt）
├── Dockerfile.build-base             # 构建基础镜像 Dockerfile
├── Dockerfile.ubuntu2404-aarch64    # ARM64 编译环境（旧）
├── docker-compose.standalone.yml     # Docker Compose 示例
├── build_standalone_arm64.sh         # arm64 构建（兼容入口）
├── setup_third_party_deps.sh         # 依赖填充
├── setup_aarch64_deps.sh             # 依赖填充（ARM64 用）
├── ubuntu-20.04-amd64.tar.gz         # ubuntu 基础镜像 (amd64)
├── ubuntu-20.04-arm64.tar.gz         # ubuntu 基础镜像 (arm64)
├── dcp-build-base-20.04-amd64.tar.gz # 构建基础镜像 (amd64，build_base_image.sh 生成)
├── dcp-build-base-20.04-arm64.tar.gz # 构建基础镜像 (arm64，build_base_image.sh 生成)
└── README.md

third_party/src/                      # 所有依赖源码包
```
