# scripts — 构建、安装、部署脚本

本目录包含 DCP 的构建、打包、安装、启停等运维脚本。

---

## 脚本清单

| 脚本 | 用途 | 用法 |
|------|------|------|
| `build.sh` | 构建入口（委托到 `bin/build.sh`） | `./scripts/build.sh [debug\|release\|clean]` |
| `build_offline_arm64.sh` | ARM64 离线环境全源码编译（无预编译依赖） | `./scripts/build_offline_arm64.sh` |
| `install.sh` | 从构建树或发布包安装到指定前缀 | `./scripts/install.sh standalone [debug\|release] [--prefix /opt/dcp]` |
| `package.sh` | 构建发布包（distributed / standalone） | `./scripts/package.sh standalone [debug\|release]` |
| `start.sh` | 启动 DCP 进程 | `./scripts/start.sh [m\|w\|s]` |
| `stop.sh` | 停止当前前缀下所有 DCP 进程 | `./scripts/stop.sh` |
| `uninstall.sh` | 根据安装清单卸载 | `./scripts/uninstall.sh --prefix /opt/dcp` |
| `check_consistency.sh` | 检查仓库文件一致性（Apache 发布用） | `./scripts/check_consistency.sh` |
| `populate_aarch64_deps.sh` | 从 Docker 镜像提取 ARM64 依赖库到 `third_party/` | `./scripts/populate_aarch64_deps.sh` |

---

## build.sh

构建 DCP 项目。委托到 `bin/build.sh`，支持三种模式：

```bash
./scripts/build.sh debug      # Debug + 测试
./scripts/build.sh release    # Release + 测试
./scripts/build.sh clean      # 清理构建目录
```

## build_offline_arm64.sh

在 ARM64 Ubuntu 24.04 离线环境中全源码编译 DCP。

前置条件：
```bash
sudo apt-get install -y build-essential cmake  # 仅需 g++/make/cmake
```

脚本自动从 `third_party/src/` 中的源码包编译 OpenSSL、Protobuf、yaml-cpp、brpc 等全部依赖。

## install.sh

从**构建树**或**发布包**安装 DCP 到目标前缀：

```bash
# 从构建树安装 Standalone 模式
./scripts/install.sh standalone debug --prefix /opt/dcp

# 从构建树安装 Distributed 模式
./scripts/install.sh distributed release --prefix /opt/dcp

# 从发布包安装
./scripts/install.sh --package dist/dcp-standalone-1.0.0-release-x86_64.tar.gz --prefix /opt/dcp

# 预览模式（不实际操作）
./scripts/install.sh standalone debug --prefix /opt/dcp --dry-run

# 强制覆盖已存在文件
./scripts/install.sh standalone debug --prefix /opt/dcp --force
```

安装内容包括：
- 二进制文件（`dcp_standalone` / `dcp_master` + `dcp_worker`）
- 共享库依赖（`ldd` 解析 + SONAME 符号链接）
- 插件（`plugin.yaml` + `model_info.json` + `lib/*.so`）
- 配置文件（`dcp.yaml` / `workers.list`）
- 启停脚本（`start.sh` / `stop.sh`）
- 安装清单（`install_manifest.txt`，供 `uninstall.sh` 使用）

## package.sh

构建可分发的 tarball 发布包：

```bash
# 分布式包（Master + Worker + PluginHost）
./scripts/package.sh distributed release

# 单机包（Standalone）
./scripts/package.sh standalone debug
```

输出：
- `dist/dcp-<version>-<mode>-<arch>.tar.gz`（分布式）
- `dist/dcp-standalone-<version>-<mode>-<arch>.tar.gz`（单机）

## start.sh / stop.sh

安装后的启停脚本（安装到 `<PREFIX>/bin/`）：

```bash
# Standalone 模式
start.sh s

# Distributed 模式
start.sh m    # 仅 Master
start.sh w    # 仅 Worker
start.sh       # 本机同时启动 Master + Worker

# 停止
stop.sh
```

环境变量 `DCP_HOME` 可指定安装前缀（默认 `/usr/local/dcp`）。

## uninstall.sh

根据安装时生成的 `install_manifest.txt` 卸载：

```bash
./scripts/uninstall.sh --prefix /opt/dcp
```

## 脚本依赖关系

```
build.sh ──► bin/build.sh
package.sh ──► build/ (构建产物)
install.sh ──► build/ 或 dist/*.tar.gz
start.sh ──► $DCP_HOME/bin/dcp_*
stop.sh ──► kill (进程名匹配)
uninstall.sh ──► install_manifest.txt
```

## 相关文档

- [bin/README.md](../bin/README.md) — bin/ 构建脚本说明
- [docker/README.md](../docker/README.md) — Docker 部署说明
- [docker/scripts/](../docker/scripts/) — Docker 构建脚本
