# scripts/deploy/ — DCP 部署脚本

本目录包含 DCP 安装、卸载、启停及 systemd 服务化所需的全部脚本和单元文件。

## 文件清单

| 文件 | 类型 | 说明 |
|---|---|---|
| `dcpctl` | 脚本 | 统一运维入口（start/stop/restart/status/uninstall） |
| `install.sh` | 脚本 | 安装脚本，支持从构建树或发布包安装 |
| `uninstall.sh` | 脚本 | 卸载脚本，按安装清单逐文件清理 |
| `start.sh` | 脚本 | 启动脚本（dcpctl 内部调用） |
| `stop.sh` | 脚本 | 停止脚本（PID 文件 + systemctl + pkill 三层兜底） |
| `dcp-plugins` | 脚本 | 插件批量管理（start/stop/status/restart/watch） |
| `dcp.service` | systemd unit | 统一服务模板（安装时替换占位符），通过 dcpctl 管理 |

---

## 快速使用

### 安装

```bash
# 从发布包安装（推荐）
sudo ./scripts/deploy/install.sh --package build/dist/dcp-standalone-*.tar.gz --prefix /opt/dcp --force

# 从构建树安装（开发机）
./scripts/deploy/install.sh standalone release --prefix /tmp/dcp-test
```

### 手动启停（非 systemd 环境）

```bash
dcpctl start -s -d     # 守护模式启动 Standalone（含插件 watchdog）
dcpctl start -m -d     # 守护模式启动 Master
dcpctl start -p        # 前台启动插件 watchdog
dcpctl status          # 查看所有服务状态
dcpctl stop            # 停止所有
```

### systemd 服务化（生产环境推荐）

安装后 service 文件中的 `@PREFIX@`、`@DCP_USER@`、`@DCP_GROUP@` 占位符已由 `install.sh` 自动替换为实际值。

```bash
# 注册服务
sudo cp /opt/dcp/systemd/dcp.service /etc/systemd/system/
sudo systemctl daemon-reload

# 开机自启
sudo systemctl enable dcp

# 启动
sudo systemctl start dcp

# 日常管理
systemctl status dcp
journalctl -u dcp -f
```

### 卸载

```bash
sudo systemctl stop dcp 2>/dev/null || true
sudo systemctl disable dcp 2>/dev/null || true
sudo rm -f /etc/systemd/system/dcp.service
sudo systemctl daemon-reload
sudo /opt/dcp/uninstall.sh --prefix /opt/dcp --force
```

---

## dcpctl 命令参考

```
dcpctl <动词> -s|-m|-w|-p [选项]

动词（不可缩写）:
  start           启动服务
  stop            停止服务（无标志 = 全部）
  restart         重启服务
  status          查看状态（无标志 = 全部）
  uninstall       卸载 DCP

标志（start/restart 必需）:
  -s              单机模式 Standalone
  -m              仅 Master 进程
  -w              仅 Worker 进程
  -p              插件进程管理

选项:
  -d, --daemon    守护模式：后台运行，崩溃自动重启
```

## 各文件详细说明

### dcpctl

统一运维入口。安装时自动创建 `/usr/local/bin/dcpctl` 软链，运维人员登录后直接敲 `dcpctl` 即可。

**双层守护机制：**
- **内层**：`dcpctl start -s` 内置 while 重启循环（指数退避），standalone 崩溃自动拉起，同时启动插件 watchdog
- **外層**：systemd `Restart=always`，dcpctl 自身崩溃由 systemd 兜底

`dcpctl start -s` 自动包含插件 watchdog，无需单独启动。

### install.sh

从构建树或发布包安装 DCP 到指定前缀。自动收集共享库依赖、安装插件、生成卸载清单。systemd service 文件中的 `@PREFIX@`/`@DCP_USER@`/`@DCP_GROUP@` 占位符在安装时自动替换为实际值。

### start.sh / stop.sh

dcpctl 内部调用的底层脚本，也可直接使用。start.sh 支持 `--daemon` 模式（nohup + PID 文件），stop.sh 用 PID 文件 + systemctl + pkill 三层兜底清理。

### dcp-plugins

插件批量管理脚本。`watch` 子命令持续监控插件状态，异常退出自动重拉。`watch --daemon` 后台运行并写 PID 文件，由 stop.sh 精确清理。

### dcp.service

统一 systemd unit 模板。单文件替代旧的两文件方案，通过 `dcpctl start -s` 一个入口管理 Standalone + 插件。

```
[Unit]
Description=DCP Service（Standalone + 插件）
After=network.target

[Service]
ExecStartPre=@PREFIX@/bin/extract-plugins.sh
ExecStart=@PREFIX@/bin/dcpctl start -s
Restart=always
```

关键设计：
- `Type=simple`：dcpctl 前台运行，systemd 管理生命周期
- `Restart=always`：dcpctl 自身崩溃后 systemd 兜底重启
- `ExecStartPre`：启动前幂等解压插件 ZIP 包
- dcpctl 内置重启循环处理 standalone 崩溃，systemd 只做最外层兜底

---

## systemd 服务依赖关系

```
multi-user.target
  └── dcp.service  (Restart=always)
        └── dcpctl start -s
              ├── dcp_standalone  (while 重启循环)
              └── dcp-plugins watch --daemon
                    ├── dcp_model_manager (plugin-1, port 8721)
                    ├── dcp_plugin_host (plugin-2, port 8722)
                    └── ...
```

---

## 与 scripts/dev/ 的区别

| | `scripts/dev/` | `scripts/deploy/` |
|---|---|---|
| 用途 | 开发机调试 | 生产部署 |
| 路径解析 | 基于源码仓库 `ROOT_DIR` | 基于安装前缀 `DCP_HOME`（自检测） |
| 进程管理 | 前台/手动 | systemd + dcpctl 双层守护 |
| 依赖 | 需要源码树 + build 目录 | 自包含，仅需安装目录 |

## 相关文档

- [docs/deploy-guide.md](../../docs/deploy-guide.md) — 完整部署指南（编译 → 打包 → 安装 → 运行）
- [docs/architecture.md](../../docs/architecture.md) — 系统架构
- [docs/config-reference.md](../../docs/config-reference.md) — 配置参考
- [docs/user-guide.md](../../docs/user-guide.md) — 用户使用指南
