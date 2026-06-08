# scripts — 构建、部署、运维脚本

按使用场景分三层：

```
scripts/
├── build/         ← 开发机：编译 + 打包
├── deploy/        ← 目标机：安装 + 运行（打包进发布包）
├── dev/           ← 源码树开发调试（不打包）
├── check_consistency.sh   ← Apache 发布一致性检查
└── README.md
```

---

## build/ — 构建与打包

在开发机上使用，产出可分发 tarball。

| 脚本 | 用途 | 用法 |
|------|------|------|
| `build.sh` | 构建入口（委托 `bin/build.sh`） | `./scripts/build/build.sh [debug\|release\|clean]` |
| `build_offline_arm64.sh` | ARM64 离线全源码编译（无需预编译依赖） | `./scripts/build/build_offline_arm64.sh [release\|debug]` |
| `package.sh` | 打包发布 tarball（distributed / standalone） | `./scripts/build/package.sh standalone [debug\|release]` |
| `populate_aarch64_deps.sh` | 从 Docker 镜像提取 ARM64 依赖到 `third_party/` | `./scripts/build/populate_aarch64_deps.sh [image]` |

### 典型流程

```bash
# 编译
./scripts/build/build.sh release

# 打包
./scripts/build/package.sh standalone release
# → dist/dcp-standalone-x.x.x-release-x86_64.tar.gz
```

---

## deploy/ — 目标机部署与运行

随发布包一起分发，在目标机上使用。安装后位于 `$PREFIX/bin/`。

| 脚本 | 用途 | 用法 |
|------|------|------|
| `install.sh` | 安装到指定前缀（从构建树或 tarball） | `./install.sh --package <tarball> --prefix /opt/dcp` |
| `uninstall.sh` | 根据安装清单卸载 | `./uninstall.sh --prefix /opt/dcp` |
| `dcp-standalone` | 启动 Standalone（自检测安装位置、自动重启） | `/opt/dcp/bin/dcp-standalone` |
| `dcp-plugins` | 插件批量管理（start/stop/status/watch） | `/opt/dcp/bin/dcp-plugins {start\|stop\|status\|restart\|watch}` |
| `start.sh` | 启动脚本（旧版） | `$PREFIX/bin/start.sh s` |
| `stop.sh` | 停止脚本 | `$PREFIX/bin/stop.sh` |

### 典型流程

```bash
# 目标机上
tar xzf dcp-standalone-x.x.x-release-x86_64.tar.gz
cd dcp-standalone-x.x.x-release-x86_64
sudo ./install.sh --prefix /opt/dcp

# 放入插件
cp *.zip /opt/dcp/plugin_zips/

# 启动
/opt/dcp/bin/dcp-standalone &         # Standalone（自动重启）
/opt/dcp/bin/dcp-plugins watch        # 插件守护模式
```

---

## dev/ — 源码树开发调试

仅在源码树中使用，不打包。

| 脚本 | 用途 | 用法 |
|------|------|------|
| `setup-host-env.sh` | 创建符号链接 + 输出 LD_LIBRARY_PATH | `source scripts/dev/setup-host-env.sh [debug\|release]` |
| `extract-plugins.sh` | 预解压 `plugin_zips/*.zip` 到 `plugins/`（幂等） | `./scripts/dev/extract-plugins.sh [--dry-run]` |
| `run-standalone.sh` | 一键启动 Standalone（自动环境准备 + 预解压 + 自动重启） | `./scripts/dev/run-standalone.sh [debug\|release]` |
| `run-plugin.sh` | 启动单个 PluginHost | `./scripts/dev/run-plugin.sh <name> <port> [build_mode]` |
| `run-all-plugins.sh` | 批量插件管理（start/stop/status/restart/watch） | `./scripts/dev/run-all-plugins.sh {start\|stop\|status\|restart\|watch} [build_mode]` |

### 典型流程

```bash
# 编译
./scripts/build/build.sh debug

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
build/build.sh                       deploy/install.sh
       │                                   │
       ▼                                   ▼
build/package.sh ──tar.gz──►  deploy/ ──► /opt/dcp/bin/
       │                         │
       │                    ┌────┴────┐
       ▼                    │         │
dev/run-*.sh           dcp-standalone dcp-plugins
dev/extract-plugins.sh      │              │
       │                    │         start/stop/watch
       ▼                    ▼
  源码树直接运行          安装后生产运行
```

- `check_consistency.sh` — Apache 发布用，独立于上述流程
- `populate_aarch64_deps.sh` — ARM64 交叉编译辅助，仅 build/ 层使用
