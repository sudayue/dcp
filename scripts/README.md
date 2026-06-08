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
| `setup-host-env.sh` | 宿主机运行环境准备（符号链接 + LD_LIBRARY_PATH） | `./scripts/setup-host-env.sh [debug\|release]` |
| `extract-plugins.sh` | 预解压 plugin_zips/*.zip 到 plugins/（纯 shell） | `./scripts/extract-plugins.sh [--dry-run]` |
| `run-standalone.sh` | 一键启动 Standalone（自动预解压 + 环境准备） | `./scripts/run-standalone.sh [debug\|release]` |
| `run-plugin.sh` | 启动单个 PluginHost 进程 | `./scripts/run-plugin.sh <plugin_name> <port> [build_mode]` |
| `run-all-plugins.sh` | 批量启动/停止/查看所有插件 | `./scripts/run-all-plugins.sh {start\|stop\|status\|restart} [build_mode]` |

---

## 宿主机运行脚本（无需 Docker）

以下 5 个脚本支持在宿主机上直接运行 DCP，无需 Docker 容器。设计原则：

- **ZIP 插件格式**：插件以 `plugin_zips/*.zip` 形式交付，内含 `model_info.json` + `lib/*.so`
- **插件不自带 plugin.yaml**：框架启动时从 `model_info.json` 自动生成
- **插件源码编译由插件方负责**：框架只处理 ZIP 格式的预编译插件

```bash
# 快速开始
./bin/build.sh debug                      # 1. 编译
./scripts/run-standalone.sh debug         # 2. 启动 Standalone（含自动预解压）
./scripts/run-all-plugins.sh start debug  # 3. 批量启动所有插件
```

### setup-host-env.sh

在项目根目录创建符号链接，指向 build 产物，并输出 `LD_LIBRARY_PATH` 设置。

```bash
./scripts/setup-host-env.sh debug        # 创建链接 + 输出环境变量
source scripts/setup-host-env.sh debug    # 同时设置环境变量到当前 shell
```

创建的链接：
- `libexec/dcp_PluginHost` → `build/<mode>/bin/dcp_PluginHost`
- `lib/libdcp_generic_plugin.so` → `build/<mode>/lib/libdcp_generic_plugin.so`
- `plugins/<name>/lib/*.so` → `build/<mode>/plugins/<name>/lib/*.so`（仅当源码目录缺少编译产物时）

### extract-plugins.sh

在启动前将 `plugin_zips/*.zip` 预解压到 `plugins/`。框架启动时检测到已解压则跳过（毫秒级），避免启动过程中阻塞在 unzip 大文件。

```bash
./scripts/extract-plugins.sh              # 解压所有 ZIP
./scripts/extract-plugins.sh --dry-run    # 仅列出将要处理的 ZIP
```

- 幂等：已解压的 ZIP 自动跳过
- 纯 shell 实现，仅依赖 unzip
- 解压目标目录名从 `model_info.json` 的 `name` 字段推导（CamelCase → snake_case）
- 不生成 plugin.yaml（框架 C++ 端兜底）

### run-standalone.sh

一键启动 Standalone 进程。自动完成：预解压 ZIP → 环境准备 → LD_LIBRARY_PATH 设置 → 启动服务。

```bash
./scripts/run-standalone.sh               # debug 模式，默认端口 8710
./scripts/run-standalone.sh release      # release 模式
```

### run-plugin.sh

启动单个插件的 PluginHost 进程，自动读取 `plugin.yaml`（若存在）或 `model_info.json` 确定 library 路径。启动后自动向 Standalone 发送 `RegisterModel` RPC 完成自注册。

```bash
./scripts/run-plugin.sh demo_model 8721        # debug 模式
./scripts/run-plugin.sh demo_model 8721 release # release 模式
```

### run-all-plugins.sh

扫描 `plugins/` 下所有有效插件目录，批量启动 PluginHost。端口从 8721 递增分配，自动跳过端口冲突和已运行的进程。

```bash
./scripts/run-all-plugins.sh start        # 启动所有插件
./scripts/run-all-plugins.sh stop         # 停止所有插件
./scripts/run-all-plugins.sh status       # 查看运行状态
./scripts/run-all-plugins.sh restart      # 重启所有插件
```

- PID 文件和日志分别存放在 `.plugin_pids/` 和 `logs/plugins/`
- 幂等：已运行的插件自动跳过
- 自动跳过无效插件（无 library、无 .so）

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
