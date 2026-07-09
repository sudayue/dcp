# scripts/deploy/ — DCP 部署脚本

本目录包含 DCP 安装、卸载、启停及 systemd 服务化所需的全部脚本和单元文件。

## 文件清单

| 文件 | 类型 | 说明 |
|---|---|---|
| `install.sh` | 脚本 | 安装脚本，支持从构建树或发布包安装 |
| `uninstall.sh` | 脚本 | 卸载脚本，按安装清单逐文件清理 |
| `start.sh` | 脚本 | 启动脚本（手动/非 systemd 环境使用） |
| `stop.sh` | 脚本 | 停止脚本（自动适配 systemctl / pkill） |
| `dcp-plugins` | 脚本 | 插件批量管理（start/stop/status/restart/watch） |
| `dcp-standalone.service` | systemd unit | Standalone 主进程服务（模板，安装时替换占位符） |
| `dcp-plugins.service` | systemd unit | 插件守护进程服务（模板，安装时替换占位符） |

---

## 快速使用

### 安装

```bash
# 从发布包安装（推荐）
sudo ./scripts/deploy/install.sh --package build/dist/dcp-standalone-*.tar.gz --prefix /opt/dcp --force

# 从构建树安装（开发机）
./scripts/deploy/install.sh standalone release --prefix /tmp/dcp-test
```

安装后目录结构参见 [docs/deploy-guide.md](../../docs/deploy-guide.md)。

### 手动启停（非 systemd 环境）

```bash
/opt/dcp/bin/start.sh s           # 启动 Standalone
/opt/dcp/bin/dcp-plugins start    # 启动插件
/opt/dcp/bin/dcp-plugins status   # 查看状态
/opt/dcp/bin/dcp-plugins stop     # 停止插件
/opt/dcp/bin/stop.sh              # 停止所有
```

### systemd 服务化（生产环境推荐）

安装后 service 文件中的 `@PREFIX@`、`@DCP_USER@`、`@DCP_GROUP@` 占位符已由 `install.sh` 自动替换为实际值。

```bash
# 注册服务
sudo cp /opt/dcp/systemd/*.service /etc/systemd/system/
sudo systemctl daemon-reload

# 开机自启
sudo systemctl enable dcp-standalone dcp-plugins

# 启动
sudo systemctl start dcp-standalone dcp-plugins

# 日常管理
systemctl status dcp-standalone dcp-plugins
journalctl -u dcp-standalone -f
```

### 卸载

```bash
# 先停 systemd 服务
sudo systemctl stop dcp-plugins dcp-standalone 2>/dev/null || true
sudo systemctl disable dcp-plugins dcp-standalone 2>/dev/null || true
sudo rm -f /etc/systemd/system/dcp-standalone.service
sudo rm -f /etc/systemd/system/dcp-plugins.service
sudo systemctl daemon-reload

# 卸载文件
sudo /opt/dcp/uninstall.sh --prefix /opt/dcp --force
```

---

## 各文件详细说明

### install.sh

从构建树或发布包安装 DCP 到指定前缀。自动收集共享库依赖、安装插件、生成卸载清单。systemd service 文件中的 `@PREFIX@`/`@DCP_USER@`/`@DCP_GROUP@` 占位符在安装时自动替换为实际值。

```
用法:
  ./scripts/deploy/install.sh distributed [debug|release] [选项]
  ./scripts/deploy/install.sh standalone  [debug|release] [选项]
  ./scripts/deploy/install.sh --package <tarball.tar.gz> [选项]

选项:
  --prefix <dir>   安装前缀（默认 /usr/local/dcp）
  --dry-run        预览模式，不实际操作
  --force          覆盖已存在文件
  -h, --help       显示帮助
```

### uninstall.sh

读取安装时生成的 `install_manifest.txt`，逆序逐文件清理，并移除空目录。

```
用法:
  ./scripts/deploy/uninstall.sh [--prefix /usr/local/dcp] [选项]

选项:
  --prefix <dir>   安装前缀
  --dry-run        预览模式
  --force          跳过确认
```

### start.sh

手动启停场景的启动脚本，自检测安装位置，自动设置 `LD_LIBRARY_PATH`。Standalone 模式内置 while 重启循环（指数退避）。systemd 模式下不经过此脚本。

```
用法:
  start.sh          本机启动 Master + Worker（分布式）
  start.sh m        仅 Master
  start.sh w        仅 Worker
  start.sh s        启动 Standalone（自动重启 + 预解压）

环境变量:
  DCP_PORT              覆盖 dcp.yaml 中的 standalone.port
  DCP_NO_AUTO_RESTART   设为 1 禁用自动重启（systemd 模式下由 service 文件设置）
  DCP_MAX_RESTART       最大重启次数（默认 5）
  DCP_RESTART_DELAY_S   初始重启延迟秒数（默认 1）
```

### stop.sh

停止所有 DCP 进程。优先通过 `systemctl stop` 优雅停止 systemd 服务，兜底 `pkill`。

```
用法:
  stop.sh

环境变量:
  DCP_HOME  安装前缀（默认 /usr/local/dcp）
```

### dcp-plugins

插件批量管理脚本，自检测安装位置。watch 模式为前台守护进程，持续监控插件状态，异常退出自动重拉。systemd 模式通过 `dcp-plugins.service` 调用 `dcp-plugins watch`。

```
用法:
  dcp-plugins start      启动所有插件
  dcp-plugins stop       停止所有插件
  dcp-plugins status     查看运行状态
  dcp-plugins restart    重启所有插件
  dcp-plugins watch      守护模式（前台运行，systemd 管理生命周期）
```

### dcp-standalone.service

Standalone 主进程 systemd unit 模板。安装时 `@PREFIX@`/`@DCP_USER@`/`@DCP_GROUP@` 替换为实际值。

关键设计：
- `Type=simple`：前台进程，systemd 不期望 daemonize
- `ExecStartPre`：启动前幂等执行 `extract-plugins.sh`
- `Restart=on-failure`：崩溃自动重启，正常退出（exit 0/SIGTERM/SIGINT）不重启
- `StartLimitBurst=5` / `StartLimitInterval=60s`：防止无限重启

### dcp-plugins.service

插件守护 systemd unit 模板。安装时占位符同样替换。

关键设计：
- `After=dcp-standalone.service`：确保 Standalone 先启动
- `Requires` + `BindsTo`：Standalone 停止时联动停止插件
- `Restart=always`（非 `on-failure`）：`BindsTo` 干净停止后仍能跟随 Standalone 恢复重启

---

## systemd 服务依赖关系

```
multi-user.target
  └── dcp-standalone.service  (Restart=on-failure)
        │
        │ Requires + BindsTo
        │
        └── dcp-plugins.service  (Restart=always)
              └── dcp-plugins watch
                    ├── dcp_model_manager (plugin-1, port 8721)
                    ├── dcp_model_manager (plugin-2, port 8722)
                    └── ...
```

---

## 与 scripts/dev/ 的区别

| | `scripts/dev/` | `scripts/deploy/` |
|---|---|---|
| 用途 | 开发机调试 | 生产部署 |
| 路径解析 | 基于源码仓库 `ROOT_DIR` | 基于安装前缀 `DCP_HOME`（自检测） |
| 进程管理 | 前台/手动 | systemd 自动管理 |
| 依赖 | 需要源码树 + build 目录 | 自包含，仅需安装目录 |

## 相关文档

- [docs/deploy-guide.md](../../docs/deploy-guide.md) — 完整部署指南（编译 → 打包 → 安装 → 运行）
- [docs/architecture.md](../../docs/architecture.md) — 系统架构
- [docs/config-reference.md](../../docs/config-reference.md) — 配置参考
- [docs/user-guide.md](../../docs/user-guide.md) — 用户使用指南
