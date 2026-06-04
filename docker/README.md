# DCP Docker 部署

---

## 架构概述

DCP 采用 **多容器部署** 架构，Master（含 Worker）和每个插件各自独立容器：

```
                    HTTP (8710)
                         │
                         ▼
              ┌─────────────────────┐
              │  dcp-master 容器     │
              │  (Standalone 模式)   │
              │  Master + Worker    │
              │  - MasterHttpService │
              │  - PluginRegService  │  ◄── RegisterModel RPC（插件自注册）
              │  - ModelRegistry     │
              │  - WorkerComponent   │
              └──────┬──────────────┘
                     │ brpc Execute RPC
          ┌──────────┼──────────┬──────────┐
          ▼          ▼          ▼          ▼
    ┌─────────┐ ┌─────────┐ ┌─────────┐ ┌─────────┐
    │ plugin  │ │ plugin  │ │ plugin  │ │ plugin  │
    │ 容器 1  │ │ 容器 2  │ │ 容器 3  │ │ 容器 N  │
    │ :8721   │ │ :8722   │ │ :8723   │ │ :872N   │
    └─────────┘ └─────────┘ └─────────┘ └─────────┘
```

关键特性：
- **自注册**：插件容器启动后通过 `RegisterModel` RPC 向 Worker 注册，无需静态配置
- **model_id**：由 `model_info.json` 的 SHA256 前 12 位 hex 生成，内容寻址，唯一且确定性
- **网络**：所有容器使用 `network_mode: host`，通过 127.0.0.1 通信
- **Master 透传**：Master 不感知具体插件，根据 `model_id`/`function` 路由到对应插件端口

---

## 快速开始（多容器模式）

```bash
# 1. 构建基础镜像（一次性）
./docker/scripts/build_base_image.sh

# 2. 构建 DCP 主程序镜像
./docker/scripts/build.sh

# 3. 放入插件 ZIP 包
mkdir -p ./plugin_zips
cp /path/to/your/*.zip ./plugin_zips/

# 4. 构建插件镜像 + 生成 docker-compose.yml
./docker/scripts/build-from-zips.sh

# 5. 启动所有容器
docker-compose up -d

# 6. 验证（插件自动注册后即可用）
curl http://127.0.0.1:8710/status
```

---

## 脚本说明

| 脚本 | 位置 | 功能 |
|------|------|------|
| `build_base_image.sh` | `scripts/` | 构建离线基础镜像 `dcp-build-base:20.04-<arch>`（一次性） |
| `build.sh` | `scripts/` | 构建 DCP 主程序镜像 `dcp-standalone:latest` |
| `build-from-zips.sh` | `scripts/` | 扫描 `./plugin_zips/*.zip`，构建插件镜像，生成 `docker-compose.yml` |
| `plugin-entrypoint.sh` | `scripts/` | 插件容器入口脚本（由 Dockerfile.plugin 调用） |
| `package.sh` | `scripts/` | 导出主程序镜像为可分发的 tar.gz 包 |
| `install.sh` | `scripts/` | 从分发包或本地镜像一键安装部署 |

---

## build_base_image.sh — 准备离线基础镜像

```bash
# 构建并导出
./docker/scripts/build_base_image.sh

# 输出文件（docker/images/ 目录下）：
#   dcp-build-base-20.04-amd64.tar.gz     # x86_64
#   dcp-build-base-20.04-arm64.tar.gz     # arm64
```

此镜像包含：编译工具链（g++, cmake, ninja）+ 预编译依赖（OpenSSL, Protobuf, yaml-cpp, brpc）。离线环境加载此镜像后构建 DCP 无需 apt。

> **arm64 镜像说明**：arm64 版本可在 x86_64 宿主机上通过 QEMU 交叉编译（`docker build --platform linux/arm64`），耗时约 70-80 分钟。有 arm64 原生机器时直接执行 `./docker/scripts/build_base_image.sh` 即可，约 5-10 分钟。

---

## build.sh — 构建 DCP 主程序镜像

```bash
# 默认构建（使用 dcp-build-base:20.04-<arch>，自动检测架构）
./docker/scripts/build.sh

# 指定标签
./docker/scripts/build.sh --tag dcp-standalone:v1.0.0

# 全量重新构建
./docker/scripts/build.sh --no-cache
```

自动检测架构并加载所需基础镜像：
- `ubuntu:20.04` — 从 `docker/images/ubuntu-20.04-<arch>.tar.gz` 离线加载
- `dcp-build-base:20.04-<arch>` — 从 `docker/images/dcp-build-base-20.04-<arch>.tar.gz` 离线加载；不可用时回退 `ubuntu:20.04`（在线 apt）

---

## build-from-zips.sh — 批量构建插件镜像

```bash
# 扫描 ./plugin_zips/*.zip，构建镜像，生成 docker-compose.yml
./docker/scripts/build-from-zips.sh

# 指定构建模式
./docker/scripts/build-from-zips.sh debug
```

**工作流程**：
1. 扫描 `plugin_zips/` 目录下所有 `.zip` 文件
2. 读取 ZIP 内的 `model_info.json`，计算 `model_id = SHA256(json)[:12]`
3. 为每个 ZIP 构建独立 Docker 镜像 `dcp-model-<model_id>:latest`
4. 自动分配端口（从 8721 开始递增）
5. 生成 `docker-compose.yml`（Master + N 个插件 service，全部 `network_mode: host`）

**ZIP 插件包要求**：
- 必须包含 `model_info.json`
- 必须包含算法 `.so` 文件（路径由 `plugin.yaml` 的 `library` 字段指定）

**ZIP 内结构示例**：
```
bellhop.zip
├── plugin.yaml              # 插件清单（library 指向算法 .so）
├── model_info.json          # 模型元信息（name, version, function 等）
└── lib/
    └── libbellhop_model.so  # 算法动态库
```

---

## 插件自注册流程

```
PluginHost 容器启动
  │
  ├─ 1. 读取 model_info.json，SHA256 → model_id（12 位 hex）
  ├─ 2. 启动 brpc Server，监听 DCP_PLUGIN_PORT
  ├─ 3. 向 WORKER_ENDPOINT 发送 RegisterModel(model_id, port, functions) RPC
  │
  ▼
Worker (PluginRegService)
  ├─ 4. VerifyPlugin — 反向 Handshake 验证插件可达
  ├─ 5. ModelRegistry::Register — 存储 model_id → port 映射
  │
  ▼
请求路由
  HTTP /api/v1/jobs {"algorithm": "bellhop-tl"}
  → MasterServiceImpl → WorkerComponentExecutor
  → WorkerComponent::FindModelByFunction("bellhop-tl") → model_id
  → WorkerComponent::Execute(model_id) → brpc Channel → PluginHost:port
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

Dockerfile.standalone（2 阶段，零 apt）          Dockerfile.plugin（单阶段）
├── Stage 1 (builder): FROM build-base           ├── FROM ubuntu:20.04
│   ├── setup_third_party_deps.sh                ├── COPY dcp_PluginHost
│   ├── bin/build.sh prod                        ├── COPY lib/*.so
│   └── ldd 收集 → /opt/dcp/                     ├── COPY plugin-entrypoint.sh
└── Stage 2 (runtime): FROM ubuntu:20.04         ├── COPY {ZIP_FILE} → unzip
    ├── COPY --from=builder /opt/dcp             └── ENTRYPOINT plugin-entrypoint.sh
    ├── COPY --from=builder /etc/ssl/certs
    └── ENTRYPOINT dcp_standalone
```

### 为什么 2 阶段（Standalone）？

- **Stage 1** 继承 `dcp-build-base`（含全部编译工具和预编译依赖），只编译 DCP 源码
- **Stage 2** 只复制运行时文件，最终镜像 ~150MB

### 为什么插件独立镜像？

- 每个插件独立部署、独立扩缩、独立更新
- 新增插件只需放入 ZIP + 重新 `build-from-zips.sh`，无需重建 Master
- 插件故障不互相影响（进程隔离）

### 离线镜像层级

```
ubuntu:20.04 (基础系统)
  └── dcp-build-base (编译工具链 + 预编译依赖)
        ├── dcp-standalone (Standalone 一体机)
        ├── dcp-master (Master 主程序)
        └── dcp-model-<name> (插件容器，每个 ZIP 对应一个)
```

离线环境部署时按需加载：

| 模式 | 所需镜像 |
|------|----------|
| Standalone 单容器 | `ubuntu` → `build-base` → `standalone` |
| 多容器生产 | `ubuntu` → `build-base` → `master` + `model-*` (N 个) |
| 纯插件编译 | `ubuntu` → `build-base`（构建时） |

所有镜像同时提供 `amd64` 和 `arm64` 版本，从 `docker/images/` 离线加载。

---

## bin/build.sh 模式

```bash
bin/build.sh debug      # Debug + 测试
bin/build.sh release    # Release + 测试
bin/build.sh prod       # Release + 无测试 + pthread（Docker 用）
bin/build.sh clean      # 清理
```

---

## Master 容器目录结构

```
/opt/dcp/
├── bin/dcp_standalone         # 主程序（Master + Worker）
├── lib/
│   ├── libbrpc.so
│   ├── libssl.so.3 / libcrypto.so.3
│   ├── libprotobuf.so.32
│   ├── libyaml-cpp.so.0.8
│   └── libdcp_generic_plugin.so
├── conf/dcp.yaml              # 配置文件
├── plugins/                   # 本地插件目录（dlopen 模式，可选）
├── plugin_zips/               # ZIP 包目录（可选）
└── logs/                      # 日志（VOLUME）
```

## 插件容器目录结构

```
/opt/dcp/
├── bin/
│   ├── dcp_PluginHost         # 插件宿主程序（brpc Server）
│   └── plugin-entrypoint.sh   # 启动脚本
├── lib/                       # 运行时依赖库
└── plugins/model/
    ├── plugin.yaml            # 插件清单
    ├── model_info.json        # 模型元信息（用于计算 model_id 和自注册）
    └── lib/
        └── lib<name>_model.so # 算法动态库
```

---

## 运行时挂载

### Master 容器

| 宿主机 | 容器内 | 权限 |
|--------|--------|------|
| `./config/dcp.yaml` | `/opt/dcp/conf/dcp.yaml` | `ro` |
| `./plugins` | `/opt/dcp/plugins` | `rw`（可选） |
| `./plugin_zips` | `/opt/dcp/plugin_zips` | `rw`（可选） |
| `dcp-logs` | `/opt/dcp/logs` | `rw` |
| `/etc/localtime` | `/etc/localtime` | `ro` |

### 插件容器

插件容器无需挂载，所有文件打包在镜像中。通过环境变量配置：

| 环境变量 | 默认值 | 说明 |
|----------|--------|------|
| `DCP_PLUGIN_PORT` | `8721` | 插件 brpc 监听端口 |
| `WORKER_ENDPOINT` | `127.0.0.1:8711` | Worker 注册端点 |

---

## 运维命令

安装后通过 `dcp-ctl`（自动软链到 `/usr/local/bin/`）管理：

```bash
dcp-ctl start           # 启动
dcp-ctl stop            # 停止
dcp-ctl restart         # 重启
dcp-ctl status          # 健康检查
dcp-ctl logs -f         # 实时日志
dcp-ctl uninstall       # 卸载（保留数据）
```

### Docker Compose 管理（多容器模式）

```bash
# 启动所有容器
docker-compose up -d

# 查看状态
docker-compose ps

# 查看日志
docker-compose logs -f master          # Master 日志
docker-compose logs -f model-<id>      # 特定插件日志

# 停止
docker-compose down
```

---

## 目录说明

```
docker/
├── Dockerfile.build-base             # 构建基础镜像
├── Dockerfile.plugin                 # 插件容器镜像（ZIP → 镜像）
├── Dockerfile.standalone             # Master 镜像（2 阶段，零 apt）
├── docker-compose.standalone.yml     # 单容器 Compose 模板
├── images/                           # 离线 Docker 镜像包（amd64 / arm64 双架构）
│   ├── ubuntu-20.04-amd64.tar.gz              # (51M)  基础系统镜像
│   ├── ubuntu-20.04-arm64.tar.gz              # (25M)
│   ├── dcp-build-base-20.04-amd64.tar.gz      # (313M) 编译基础镜像（工具链+预编译依赖）
│   ├── dcp-build-base-20.04-arm64.tar.gz      # (302M)
│   ├── dcp-standalone-latest-amd64.tar.gz     # (77M)  Standalone 一体机镜像
│   ├── dcp-standalone-latest-arm64.tar.gz     # (74M)
│   ├── dcp-master-1.0.0-amd64.tar.gz          # (76M)  Master（多容器模式）
│   ├── dcp-master-1.0.0-arm64.tar.gz          # (74M)
│   ├── dcp-model-demomodel-1.0-amd64.tar.gz   # (79M)  Demo 插件镜像
│   ├── dcp-model-demomodel-1.0-arm64.tar.gz   # (76M)
│   ├── dcp-model-ram-linux-lib-1.5-amd64.tar.gz # (79M) RAM 传播模型插件镜像
│   └── dcp-model-ram-linux-lib-1.5-arm64.tar.gz # (76M)
├── scripts/                          # 构建/部署脚本
│   ├── build.sh                      # 构建 Master 镜像
│   ├── build_base_image.sh           # 构建离线基础镜像
│   ├── build-from-zips.sh            # 批量构建插件镜像 + 生成 docker-compose.yml
│   ├── install.sh                    # 一键安装部署
│   ├── package.sh                    # 镜像分发包导出
│   ├── plugin-entrypoint.sh          # 插件容器入口
│   └── setup_third_party_deps.sh     # 依赖填充
├── README.md                         # 本文件
└── INSTALL.txt                       # 完整部署指南

third_party/src/                      # 所有依赖源码包
```
