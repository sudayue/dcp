# scripts — 构建、部署、运维脚本

按使用场景分三层：

```
scripts/
├── build/         ← 开发机：编译 + 打包
├── deploy/        ← 目标机：安装 + 运行（打包进发布包）
├── dev/           ← 源码树开发调试（不打包）
└── README.md
```

---

## 根目录 — 开发与质量入口

| 脚本 | 用途 | 用法 |
|------|------|------|
| `build.sh` | Conan + Ninja 增量构建 | `./scripts/build.sh debug` |
| `run_tests.sh` | 按 suite/regex 编译并运行测试 | `./scripts/run_tests.sh debug --suite master` |
| `verify.sh` | 格式、静态分析和组合验证 | `./scripts/verify.sh --help` |

`verify.sh` 委托同目录的 `verify.py`，只使用 Python 标准库。
format/tidy 显式选择文件或 `--all`；quick 选择测试范围；full 执行完整检查。
工具固定 LLVM 18，详细前提和结果边界见 [验证约定](../docs/verification.md)。

## build/ — 构建与打包

在开发机上使用，产出可分发 tarball。

| 脚本 | 用途 | 用法 |
|------|------|------|
| `package.sh` | 打包发布 tarball（distributed / standalone） | `./scripts/build/package.sh standalone [debug\|release]` |
| `prepare_source_cache.sh` | x86_64 联网机准备 Conan source cache tarball（离线构建用） | `./scripts/build/prepare_source_cache.sh [release\|debug] [amd64\|aarch64]` |

### 典型流程

```bash
# 编译
./scripts/build.sh release

# 打包
./scripts/build/package.sh standalone release
# → dist/start.sh-x.x.x-release-x86_64.tar.gz
```

---

## deploy/ — 目标机部署与运行

随发布包一起分发，在目标机上使用。安装后位于 `$PREFIX/bin/`。

| 脚本 | 用途 | 用法 |
|------|------|------|
| `install.sh` | 安装到父前缀下的 `dcp/`（从构建树或 tarball） | `./install.sh --prefix /opt` |
| `uninstall.sh` | 根据安装清单卸载 | `./uninstall.sh --prefix /opt/dcp` |
| `dcpctl` | 统一运维入口（薄封装） | `dcpctl start\|stop\|restart\|status` |
| `start.sh` | 启动脚本（写 PID 文件） | `$PREFIX/bin/start.sh standalone` |
| `stop.sh` | 停止脚本（PID 文件策略） | `$PREFIX/bin/stop.sh standalone` |
| `systemd/` | systemd 服务单元文件 | 见 deploy/README.md |

### 典型流程

```bash
# 目标机上
tar xzf dcp-standalone-x.x.x-release-x86_64.tar.gz
cd dcp-standalone-x.x.x-release-x86_64
sudo ./install.sh --prefix /opt

# 启动
dcpctl start standalone

# 查看状态
dcpctl status

# systemd 方式（生产推荐）
sudo cp /opt/dcp/systemd/dcp-standalone.service /etc/systemd/system/
sudo systemctl daemon-reload
sudo systemctl enable --now dcp-standalone
```

---

## dev/ — 源码树开发调试

仅在源码树中使用，不打包。

| 脚本 | 用途 | 用法 |
|------|------|------|
| `setup-host-env.sh` | 在 `runtime/` 下创建符号链接 + 输出 LD_LIBRARY_PATH | `source scripts/dev/setup-host-env.sh [debug\|release]` |
| `run-standalone.sh` | 一键启动 Standalone（自动环境准备 + 自动重启） | `./scripts/dev/run-standalone.sh [debug\|release]` |
| `run-plugin.sh` | 启动单个 PluginHost | `./scripts/dev/run-plugin.sh <name> <port> [build_mode]` |
| `run-all-plugins.sh` | 批量插件管理（start/stop/status/restart/watch） | `./scripts/dev/run-all-plugins.sh {start\|stop\|status\|restart\|watch} [build_mode]` |

### 典型流程

```bash
# 编译
./scripts/build.sh debug

# 启动 Standalone（终端 1）
./scripts/dev/run-standalone.sh debug

# 批量启动插件（终端 2）
./scripts/dev/run-all-plugins.sh start debug
```

---

## 脚本关系图

```
开发机                                目标机
──────                               ──────
scripts/build.sh                       deploy/install.sh
       │                                   │
       ▼                                   ▼
build/package.sh ──tar.gz──►  deploy/ ──► /opt/dcp/bin/
       │                         │
       │                    ┌────┴────┐
       ▼                    │         │
dev/run-*.sh           dcpctl    systemd/
       │                    │              │
       │                    │    start/stop/status
       ▼                    ▼
  源码树直接运行          安装后生产运行
```
