# DCP Standalone 部署指南

本文档涵盖 DCP Standalone 单机模式从**源码编译**到**生产部署**的完整流程。

## 目录

- [1. 前置条件](#1-前置条件)
- [2. 源码编译](#2-源码编译)
- [3. 打包](#3-打包)
- [4. 传输到目标机器](#4-传输到目标机器)
- [5. 安装](#5-安装)
- [6. 配置调整](#6-配置调整)
- [7. 运行](#7-运行)
- [8. systemd 服务化（生产推荐）](#8-systemd-服务化生产推荐)
- [9. 健康验证](#9-健康验证)
- [10. 升级](#10-升级)
- [11. 卸载](#11-卸载)
- [12. 排障](#12-排障)

---

## 1. 前置条件

### 编译机（开发环境）

| 依赖 | 最低版本 | 说明 |
|---|---|---|
| Ubuntu / Debian | 20.04+ | 其他 Linux 发行版需对应调整 |
| g++ | 9+ | C++17 支持 |
| cmake | 3.16+ | 构建系统 |
| make | 任意 | 构建工具 |
| unzip | 任意 | 插件解压（目标机器也需要） |

```bash
# 编译机安装依赖
sudo apt-get install -y build-essential cmake
```

### 目标机器（部署环境）

| 依赖 | 说明 |
|---|---|
| Linux (x86_64 / aarch64) | 与编译架构一致 |
| systemd | 进程守护（可选，推荐） |
| unzip | 插件 ZIP 解压 |

```bash
# 目标机器安装运行时依赖
sudo apt-get install -y unzip
```

---

## 2. 源码编译

项目使用 Conan 2 管理依赖，并由统一脚本生成 Ninja 构建。

```bash
cd /path/to/dcp

# Debug 构建
./scripts/build.sh debug

# Release 构建
./scripts/build.sh release

# 完整测试
./scripts/run_tests.sh
```

### 编译产物

```
build/release/
├── bin/
│   └── dcp_plugin_host          # 插件宿主进程
├── src/
│   ├── master/dcp_master           # Master 进程
│   ├── worker/dcp_worker           # Worker 进程
│   ├── standalone/dcp_standalone   # Standalone 进程
│   └── plugins/ModelManager/dcp_model_manager  # ZIP 算法包宿主
└── plugins/
    └── <plugin-name>/           # 各插件产物
        ├── plugin.yaml
        └── lib/*.so
```

### 编译选项

| 参数 | 说明 |
|---|---|
| `release` / `debug` | 构建类型，默认 `release` |
| `--skip-deps` | 跳过第三方库编译（仅当 `third_party/build/<arch>/` 已存在时可用） |
| `-j<N>` | 并行编译数，默认 `$(nproc)` |

---

## 3. 打包

将构建产物、插件、共享库依赖、配置、启停脚本、systemd 服务文件打包为自包含的 tar.gz 发布包。

```bash
# Standalone 单机模式打包
./scripts/build/package.sh standalone release

# 产物路径
ls build/dist/dcp-standalone-*.tar.gz
# 示例：build/dist/dcp-standalone-1.0.0-release-x86_64.tar.gz
```

### 打包产物结构

```
dcp-standalone-1.0.0-release-x86_64/
├── bin/
│   ├── dcp_standalone           # Standalone 主程序
│   ├── extract-plugins.sh       # ZIP 插件预解压脚本
│   ├── dcp-plugins              # 插件批量管理脚本
│   ├── start.sh                 # 启动脚本（systemd 环境兜底）
│   ├── stop.sh                  # 停止脚本
├── lib/
│   ├── libbrpc.so               # brpc RPC 框架
│   ├── libprotobuf.so.32        # Protobuf 序列化
│   ├── libgflags.so.2.2         # 命令行参数解析
│   ├── libcrypto.so.3           # OpenSSL 加密
│   ├── libssl.so.3              # OpenSSL SSL/TLS
│   ├── libleveldb.so.1          # LevelDB 键值存储
│   ├── libyaml-cpp.so.0.8       # YAML 配置解析
│   └── libz.so.1                # zlib 压缩
├── libexec/
│   ├── dcp_plugin_host           # 插件宿主进程（框架内部使用）
│   └── dcp_model_manager         # ZIP 算法包宿主
├── systemd/
│   ├── dcp-standalone.service   # Standalone systemd unit
│   └── dcp-plugins.service      # 插件守护 systemd unit
├── conf/
│   ├── dcp.yaml                 # 主配置文件
│   └── PROPOGATION.json         # 插件 catalog（可选）
├── plugins/                     # 预构建的插件目录
│   └── <plugin-name>/
│       ├── plugin.yaml
│       ├── model_info.json
│       └── lib/*.so
├── plugin_zips/                 # 空目录占位（用户放入 ZIP 插件包）
├── docs/                        # 参考文档
├── README.txt
├── install.sh                   # 安装脚本
└── uninstall.sh                 # 卸载脚本
```

> **注意**：共享库依赖通过 `ldd` 自动解析收集，确保目标机器无需安装第三方运行时库。

---

## 4. 传输到目标机器

```bash
# 方式 1：scp
scp build/dist/dcp-standalone-1.0.0-release-x86_64.tar.gz user@target-host:/tmp/

# 方式 2：rsync（支持断点续传）
rsync -avP build/dist/dcp-standalone-1.0.0-release-x86_64.tar.gz user@target-host:/tmp/

# 方式 3：U 盘 / 共享存储
cp build/dist/dcp-standalone-1.0.0-release-x86_64.tar.gz /mnt/usb/
```

---

## 5. 安装

### 5.1 解包

```bash
cd /tmp
tar -xzf dcp-standalone-1.0.0-release-x86_64.tar.gz
cd dcp-standalone-1.0.0-release-x86_64
```

### 5.2 创建专用用户（推荐）

```bash
# 创建系统用户（不可登录）
sudo useradd -r -s /sbin/nologin -d /opt/dcp dcp
```

### 5.3 执行安装

```bash
# 安装到 /opt/dcp（默认）
sudo ./install.sh --package /tmp/dcp-standalone-1.0.0-release-x86_64.tar.gz --prefix /opt/dcp --force

# 安装到自定义路径
sudo ./install.sh --package /tmp/dcp-standalone-1.0.0-release-x86_64.tar.gz --prefix /home/dcp/app --force
```

### 5.4 设置权限

```bash
# 将安装目录所有权赋予 dcp 用户
sudo chown -R dcp:dcp /opt/dcp

# 确保可执行文件有执行权限
sudo chmod +x /opt/dcp/bin/*
sudo chmod +x /opt/dcp/libexec/*
```

### 5.5 安装后目录结构

```
/opt/dcp/
├── bin/
│   ├── dcp_standalone
│   ├── extract-plugins.sh
│   ├── dcp-plugins
│   ├── start.sh
│   ├── stop.sh
├── lib/
│   └── ... (共享库)
├── libexec/
│   ├── dcp_plugin_host
│   └── dcp_model_manager
├── systemd/
│   ├── dcp-standalone.service
│   └── dcp-plugins.service
├── conf/
│   ├── dcp.yaml
│   └── PROPOGATION.json
├── plugins/
│   └── <plugin-name>/
├── plugin_zips/
├── install_manifest.txt          # 安装清单（卸载时使用）
├── docs/
├── install.sh
└── uninstall.sh
```

---

## 6. 配置调整

### 6.1 主配置文件

编辑 `/opt/dcp/conf/dcp.yaml`：

```yaml
# Standalone 进程配置
standalone:
  port: 8710                   # HTTP 服务端口
  max_completed_jobs: 100      # 已完成作业缓存上限
  plugin_database_path: "data/plugins.db"
  allowed_plugin_endpoint_hosts: []

# 插件配置
plugin:
  catalog_path: "PROPOGATION.json"  # catalog 文件名
  security:
    registration_secret: "<由部署系统注入的高熵密钥>"

# 日志配置
logging:
  level: "INFO"                # 日志级别：DEBUG / INFO / WARNING / ERROR
  max_size: 52428800
  max_files: 5
  console: false
```

### 6.2 自定义端口

```bash
# 方式 1：直接修改 dcp.yaml
sudo sed -i 's/port: 8710/port: 8720/' /opt/dcp/conf/dcp.yaml

# 方式 2：通过环境变量（仅 start.sh 模式生效）
DCP_PORT=8720 /opt/dcp/bin/start.sh s

# 方式 3：systemd 模式 — 修改 service 文件中的环境变量
sudo systemctl edit dcp-standalone.service
# 添加：
# [Service]
# Environment="DCP_PORT=8720"
```

### 6.3 添加 ZIP 插件

将 `.zip` 插件包放入 `plugin_zips/` 目录，插件会在启动时自动解压：

```bash
cp my-model-v1.0.0.zip /opt/dcp/plugin_zips/

# 手动预解压（无需重启即可验证）
/opt/dcp/bin/extract-plugins.sh

# 查看解压结果
ls /opt/dcp/plugins/
```

Worker/Standalone 不拉起插件。解压完成后必须由 `dcp-plugins`、systemd 或 Kubernetes 启动 `dcp_model_manager`，插件随后主动注册并续租。

### 6.4 跨主机安全

- Master、Worker、Standalone 和插件进程必须使用相同的非空注册密钥。
- 为 Worker 配置最小 `allowed_plugin_endpoint_hosts`，不要允许云元数据地址或无边界网段。
- 跨主机链路通过 mTLS sidecar 加密，DCP 进程只监听回环地址；证书轮换使用双信任窗口。
- 确保节点时钟同步，偏差超过五分钟会导致 HMAC 请求被拒绝。

详细配置和轮换流程见 [plugin-security.md](plugin-security.md)。

---

## 7. 运行

### 7.1 手动运行（调试/非 systemd 环境）

```bash
# 启动 Standalone（前台运行，Ctrl+C 停止）
/opt/dcp/bin/start.sh s

# 另开终端，启动所有插件
/opt/dcp/bin/dcp-plugins start

# 查看插件状态
/opt/dcp/bin/dcp-plugins status

# 停止
/opt/dcp/bin/dcp-plugins stop
/opt/dcp/bin/stop.sh
```

`start.sh s` 内置了异常自动重启（指数退避），可通过环境变量控制：

| 环境变量 | 默认值 | 说明 |
|---|---|---|
| `DCP_NO_AUTO_RESTART` | `0` | 设为 `1` 禁用自动重启 |
| `DCP_MAX_RESTART` | `5` | 最大重启次数 |
| `DCP_RESTART_DELAY_S` | `1` | 初始重启延迟（秒），指数退避 |

### 7.2 插件管理

```bash
/opt/dcp/bin/dcp-plugins start     # 启动所有插件（已运行的跳过）
/opt/dcp/bin/dcp-plugins stop      # 停止所有插件
/opt/dcp/bin/dcp-plugins status    # 查看运行状态
/opt/dcp/bin/dcp-plugins restart   # 重启所有插件
/opt/dcp/bin/dcp-plugins watch     # 守护模式：持续监控，异常自动重启
```

---

## 8. systemd 服务化（生产推荐）

systemd 方式相比手动 `start.sh` 的优势：

| 特性 | systemd | start.sh |
|---|---|---|
| 脱离终端运行 | ✅ 原生支持 | ❌ 需 nohup & |
| 崩溃自动重启 | ✅ `Restart=on-failure` | ✅ while 循环（shell 层） |
| 开机自启 | ✅ `systemctl enable` | ❌ 需手动配置 rc.local |
| 日志管理 | ✅ journald 自动收集 | ❌ 需自行重定向 |
| 进程生命周期 | ✅ 统一管理 | ⚠️ 需多脚本配合 |
| 启动依赖 | ✅ `After`/`Requires` | ❌ 需手动 sleep |

### 8.1 安装 systemd 服务

```bash
# 拷贝 service 文件到 systemd 目录
sudo cp /opt/dcp/systemd/*.service /etc/systemd/system/

# 重载 systemd 配置
sudo systemctl daemon-reload
```

### 8.2 启动服务

```bash
# 启动 Standalone（会自动触发 ExecStartPre 预解压插件）
sudo systemctl start dcp-standalone

# 确认 Standalone 就绪后启动插件守护
sudo systemctl start dcp-plugins

# 查看状态
sudo systemctl status dcp-standalone dcp-plugins
```

### 8.3 设置开机自启

```bash
sudo systemctl enable dcp-standalone
sudo systemctl enable dcp-plugins

# 验证已启用
systemctl is-enabled dcp-standalone dcp-plugins
# 输出：enabled
#       enabled
```

### 8.4 日常管理

```bash
# 查看状态
systemctl status dcp-standalone dcp-plugins

# 停止服务
sudo systemctl stop dcp-plugins      # 先停插件
sudo systemctl stop dcp-standalone   # 再停主进程

# 重启服务
sudo systemctl restart dcp-standalone
sudo systemctl restart dcp-plugins

# 查看实时日志
journalctl -u dcp-standalone -f
journalctl -u dcp-plugins -f

# 查看最近 100 行日志
journalctl -u dcp-standalone -n 100

# 查看本次启动以来的日志
journalctl -u dcp-standalone -b

# 查看指定时间段日志
journalctl -u dcp-standalone --since "2026-06-25 10:00:00" --until "2026-06-25 12:00:00"
```

### 8.5 服务依赖关系

```
multi-user.target
  └── dcp-standalone.service    (Restart=on-failure)
        └── dcp-plugins.service  (Requires + BindsTo, Restart=on-failure)
```

- `dcp-plugins` 依赖 `dcp-standalone`，Standalone 先于插件启动
- `BindsTo`：Standalone 停止时，插件服务自动停止
- 两个服务都配置了 `Restart=on-failure`，异常退出 5 秒后自动重启
- 60 秒内最多重启 5 次（防止无限重启耗尽资源）

### 8.6 自定义 systemd 配置

```bash
# 覆盖默认配置（不修改原文件）
sudo systemctl edit dcp-standalone.service

# 例如修改端口：
# [Service]
# Environment="DCP_PORT=8720"

# 修改后重载并重启
sudo systemctl daemon-reload
sudo systemctl restart dcp-standalone
```

---

## 9. 健康验证

### 9.1 进程检查

```bash
# systemd 模式
systemctl is-active dcp-standalone dcp-plugins
# 预期输出：active active

# 手动模式
pgrep -a dcp_standalone
pgrep -a dcp_plugin_host
```

### 9.2 端口检查

```bash
# 确认 Standalone HTTP 端口在监听
ss -tlnp | grep 8710
# 预期输出：LISTEN  0  4096  0.0.0.0:8710  ...  dcp_standalone

# 确认插件端口在监听（从 8721 开始递增）
ss -tlnp | grep dcp_plugin_host
```

### 9.3 API 功能验证

```bash
# 基础连通性
curl http://127.0.0.1:8710/

# 查询可用算法
curl http://127.0.0.1:8710/api/dcp/v1/algorithms
# 预期：返回已注册的算法列表

# 查询模型元数据
curl http://127.0.0.1:8710/api/dcp/v1/models
# 预期：返回 ZIP 插件的 model_info.json 内容

# 提交计算作业
curl -X POST http://127.0.0.1:8710/api/dcp/v1/jobs/calculate \
  -H "Content-Type: application/json" \
  -d '{
    "plugin_id": "<你的插件ID>",
    "input_payload": "{\"freq\":100}"
  }'
```

### 9.4 崩溃恢复验证

```bash
# 模拟 Standalone 崩溃
sudo kill -SEGV $(pgrep dcp_standalone)

# 等待 6 秒后检查是否自动恢复
sleep 6
systemctl is-active dcp-standalone
# 预期输出：active

# 查看重启日志
journalctl -u dcp-standalone -n 20 | grep -i "restart\|start"
```

### 9.5 共享库兼容性诊断

```bash
# 检查 .so 文件与当前 CPU 的指令集兼容性
```

---

## 10. 升级

### 10.1 systemd 模式升级

```bash
# 1. 停止服务
sudo systemctl stop dcp-plugins
sudo systemctl stop dcp-standalone

# 2. 备份当前版本
sudo cp -r /opt/dcp /opt/dcp.bak.$(date +%Y%m%d)

# 3. 解压新版本
cd /tmp
tar -xzf dcp-standalone-2.0.0-release-x86_64.tar.gz
cd dcp-standalone-2.0.0-release-x86_64

# 4. 覆盖安装
sudo ./install.sh --package /tmp/dcp-standalone-2.0.0-release-x86_64.tar.gz --prefix /opt/dcp --force

# 5. 恢复自定义配置（如有）
sudo cp /opt/dcp.bak.20260625/conf/dcp.yaml /opt/dcp/conf/dcp.yaml

# 6. 恢复权限
sudo chown -R dcp:dcp /opt/dcp

# 7. 启动服务
sudo systemctl start dcp-standalone
sudo systemctl start dcp-plugins

# 8. 验证
systemctl status dcp-standalone dcp-plugins
curl http://127.0.0.1:8710/api/dcp/v1/algorithms

# 9. 确认无问题后清理备份
sudo rm -rf /opt/dcp.bak.20260625
```

### 10.2 回滚

```bash
sudo systemctl stop dcp-plugins dcp-standalone
sudo rm -rf /opt/dcp
sudo mv /opt/dcp.bak.20260625 /opt/dcp
sudo systemctl start dcp-standalone dcp-plugins
```

---

## 11. 卸载

```bash
# 1. 停止 systemd 服务
sudo systemctl stop dcp-plugins dcp-standalone 2>/dev/null || true
sudo systemctl disable dcp-plugins dcp-standalone 2>/dev/null || true
sudo rm -f /etc/systemd/system/dcp-standalone.service
sudo rm -f /etc/systemd/system/dcp-plugins.service
sudo systemctl daemon-reload

# 2. 使用卸载脚本清理文件
sudo /opt/dcp/uninstall.sh --prefix /opt/dcp --force

# 3. 删除用户（可选）
sudo userdel dcp 2>/dev/null || true
```

卸载脚本根据安装时生成的 `install_manifest.txt` 逐文件清理，不会误删用户自行放入的文件（如 `plugin_zips/` 中的 ZIP 包）。

---

## 12. 排障

### 12.1 服务启动失败

```bash
# 查看详细日志
journalctl -u dcp-standalone -n 50 --no-pager

# 常见原因：
# - 端口被占用：修改 dcp.yaml 中的 standalone.port
# - 配置文件语法错误：检查 YAML 格式
# - 权限不足：检查 /opt/dcp 目录属主是否为 dcp
```

### 12.2 插件无法启动

```bash
# 检查插件目录结构
ls -la /opt/dcp/plugins/<plugin-name>/

# 必须包含：
# - plugin.yaml（算法声明）
# - lib/*.so（算法动态库）
# 或
# - model_info.json（ZIP 插件元数据）

# 查看插件日志
journalctl -u dcp-plugins -n 50 --no-pager

# 手动测试插件启动
/opt/dcp/bin/dcp-plugins start
/opt/dcp/bin/dcp-plugins status
```

### 12.3 端口冲突

```bash
# 查看端口占用
ss -tlnp | grep -E "8710|8721|8722|8723"

# 修改 Standalone 端口
sudo sed -i 's/port: 8710/port: 8720/' /opt/dcp/conf/dcp.yaml
sudo systemctl restart dcp-standalone
```

### 12.4 共享库缺失

```bash
# 检查二进制依赖
ldd /opt/dcp/bin/dcp_standalone | grep "not found"

# 如果有 "not found"，说明打包时依赖收集不完整
# 临时解决：手动补充 LD_LIBRARY_PATH
# 永久解决：重新在编译机上打包（确保 Conan 构建产物完整，conanrun.sh 可解析传递依赖）
```

### 12.5 systemd 无限重启

```bash
# 如果服务反复崩溃重启，先停止服务排查
sudo systemctl stop dcp-standalone

# 手动前台运行查看错误
cd /opt/dcp
LD_LIBRARY_PATH=/opt/dcp/lib ./bin/dcp_standalone --config=conf/dcp.yaml

# 根据错误输出修复后重新启动
sudo systemctl start dcp-standalone
sudo systemctl reset-failed dcp-standalone  # 重置失败计数
```

### 12.6 日志级别调整

```bash
# 临时调整（重启后恢复）
sudo sed -i 's/level: "INFO"/level: "DEBUG"/' /opt/dcp/conf/dcp.yaml
sudo systemctl restart dcp-standalone

# 查看 DEBUG 日志
journalctl -u dcp-standalone -f
```

---

## 快速参考卡片

```bash
# === 编译机 ===
./scripts/build/package.sh standalone release             # 打包
scp build/dist/dcp-standalone-*.tar.gz user@target:/tmp/        # 传输

# === 目标机器 ===
sudo useradd -r -s /sbin/nologin -d /opt/dcp dcp          # 创建用户
cd /tmp && tar -xzf dcp-standalone-*.tar.gz                # 解包
cd dcp-standalone-*                                        #
sudo ./install.sh --package /tmp/dcp-standalone-*.tar.gz --prefix /opt/dcp --force  # 安装
sudo chown -R dcp:dcp /opt/dcp                            # 授权
sudo cp /opt/dcp/systemd/*.service /etc/systemd/system/   # 注册服务
sudo systemctl daemon-reload                              # 重载
sudo systemctl enable dcp-standalone dcp-plugins          # 开机自启
sudo systemctl start dcp-standalone dcp-plugins           # 启动

# === 验证 ===
systemctl status dcp-standalone dcp-plugins               # 状态
curl http://127.0.0.1:8710/api/dcp/v1/algorithms          # API 测试
journalctl -u dcp-standalone -f                           # 日志
```

## 相关文档

- [architecture.md](architecture.md) — 系统架构
- [config-reference.md](config-reference.md) — YAML 配置参考
- [developer-guide.md](developer-guide.md) — 开发者指南
- [user-guide.md](user-guide.md) — 用户使用指南
- [http-api.md](http-api.md) — HTTP API 参考
