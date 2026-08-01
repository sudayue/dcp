# scripts/deploy/ — DCP 部署脚本

本目录包含 DCP 安装、卸载、启停及 systemd 服务化所需的全部脚本和单元文件。

## 文件清单

| 文件 | 类型 | 说明 |
|---|---|---|
| `dcpctl` | 脚本 | 统一运维入口（薄封装，委托 start.sh/stop.sh） |
| `install.sh` | 脚本 | 安装脚本，支持从构建树或发布包安装 |
| `uninstall.sh` | 脚本 | 卸载脚本，安全检查后删除安装目录 |
| `start.sh` | 脚本 | 启动脚本（写 PID 文件，不含 supervisor 循环） |
| `stop.sh` | 脚本 | 停止脚本（纯 PID 文件策略，SIGTERM → SIGKILL） |
| `systemd/` | 目录 | systemd 服务单元文件 |

---

## 快速使用

### 安装

```bash
# 从构建树安装（开发机）
./scripts/deploy/install.sh --build-type debug --prefix /opt
# 实际安装目录为 /opt/dcp

# 从发布包安装（推荐）
cd dcp-standalone-*/ && ./install.sh --prefix /opt
```

### dcpctl 命令

```bash
dcpctl start master|worker|standalone    # 启动服务
dcpctl stop master|worker|standalone     # 停止服务
dcpctl restart master|worker|standalone  # 重启服务
dcpctl start plugin <name>               # 启动插件
dcpctl stop plugin <name>                # 停止插件
dcpctl restart plugin <name>             # 重启插件
dcpctl plugin verify <name>              # 验证插件配置
dcpctl status                            # 查看所有状态
dcpctl status plugins                    # 查看插件状态
dcpctl status workers                    # 查看 Worker 状态
dcpctl status --format=json              # JSON 格式输出
```

### systemd 服务化（生产环境推荐）

安装后 systemd 单元文件位于 `<prefix>/systemd/`。

```bash
# 注册服务
sudo cp /opt/dcp/systemd/dcp-standalone.service /etc/systemd/system/
sudo systemctl daemon-reload

# 开机自启
sudo systemctl enable dcp-standalone

# 启动
sudo systemctl start dcp-standalone

# 日常管理
systemctl status dcp-standalone
journalctl -u dcp-standalone -f
```

分布式模式下分别管理 master 和 worker：

```bash
sudo systemctl enable --now dcp-master
sudo systemctl enable --now dcp-worker
```

插件使用模板单元：

```bash
# 启动名为 bellhop 的 model 插件
sudo systemctl start dcp-model@bellhop

# 启动名为 demo 的 host 插件
sudo systemctl start dcp-host@demo
```

### 卸载

```bash
sudo systemctl stop dcp-standalone 2>/dev/null || true
sudo systemctl disable dcp-standalone 2>/dev/null || true
sudo rm -f /etc/systemd/system/dcp-*.service
sudo systemctl daemon-reload
sudo /opt/dcp/uninstall.sh --prefix /opt --force
```

---

## 插件配置路径

插件使用固定配置路径，不做动态端口分配：

```
config/plugins/models/<name>.yaml   # Model 插件配置
config/plugins/hosts/<name>.yaml    # Host 插件配置
```

配置文件中包含固定的 endpoint 地址，dcpctl 从中读取端点信息用于状态展示。

---

## 设计原则

- **dcpctl 是薄封装**：不包含 Plugin 业务逻辑（不解析插件包 model_info.json / plugin.yaml，无 tar/unzip；仅读取实例配置 YAML，状态展示只读查询运行态数据库）
- **start.sh 只负责启动**：读配置、创建目录、启动进程、写 PID 文件
- **stop.sh 只负责停止**：读 PID、SIGTERM、等待、SIGKILL、删 PID 文件
- **无 supervisor 循环**：进程重启由 systemd `Restart=on-failure` 负责
- **无动态端口**：所有端点来自固定配置文件
- **无 pgrep/pkill**：仅通过 PID 文件管理进程

---

## systemd 服务依赖关系

```
multi-user.target
  ├── dcp-standalone.service  (单机模式)
  ├── dcp-master.service      (分布式)
  ├── dcp-worker.service      (分布式, After=dcp-master)
  ├── dcp-model@<name>.service  (Model 插件, After=dcp-worker)
  └── dcp-host@<name>.service   (Host 插件, After=dcp-worker)
```

---

## 与 scripts/dev/ 的区别

| | `scripts/dev/` | `scripts/deploy/` |
|---|---|---|
| 用途 | 开发机调试 | 生产部署 |
| 路径解析 | 基于源码仓库 `ROOT_DIR` | 基于安装前缀（自检测） |
| 进程管理 | 前台/手动 | systemd + PID 文件 |
| 依赖 | 需要源码树 + build 目录 | 自包含，仅需安装目录 |

## 相关文档

- [docs/reference.md](../../docs/reference.md) — 完整部署指南
- [docs/architecture.md](../../docs/architecture.md) — 系统架构
