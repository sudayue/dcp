# DCP Docker 部署

DCP 采用 **多容器部署** 架构，Master（含 Worker 组件）和每个插件各自独立容器，通过 brpc 通信。

---

## 架构概述

```
                    HTTP (8710)
                         │
                         ▼
              ┌─────────────────────┐
              │  dcp-master 容器     │
              │  (Standalone 模式)   │
              │  - MasterHttpService │  ◄── HTTP API（提交/查询作业）
              │  - PluginRegService  │  ◄── RegisterModel RPC（插件自注册）
              │  - PluginRegistry     │  ◄── plugin_id → port 路由表
              │  - PluginMetaStore   │  ◄── 模型元数据（ListModels 查询）
              │  - WorkerComponent   │  ◄── 执行路由 + Channel 池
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
- **自注册**：插件容器启动后自动向 Worker 发送 `RegisterModel` RPC，无需静态配置
- **model_id**：由 `model_info.json` 的 SHA256 前 12 位 hex 生成，内容寻址，唯一且确定性
- **网络**：所有容器使用 `network_mode: host`，通过 127.0.0.1 通信
- **Master 透传**：Master 不感知具体插件，根据 `plugin_id`/`function` 路由到对应插件端口

---

## 快速开始

### 单容器模式（Standalone）

```bash
# 1. 构建基础镜像（一次性，包含工具链 + 预编译依赖）
./docker/scripts/build_base_image.sh

# 2. 构建 DCP Standalone 镜像
./docker/scripts/build.sh --tag dcp-standalone:latest-amd64

# 3. 打包为分发包（含 install.sh + plugin_zips/）
./docker/scripts/package.sh --tag dcp-standalone:latest-amd64 --with-config

# 4. 将分发包拷贝到目标机器，解压安装
tar xzf build/dist/dcp-standalone-docker-*-amd64.tar.gz
cd dcp-standalone-docker-*-amd64/
cp /path/to/plugins/*.zip plugin_zips/   # 预置插件 ZIP
sudo ./install.sh --start

# 5. 验证
curl http://127.0.0.1:8710/api/dcp/v1/algorithms
```

### 多容器模式（Docker Compose）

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
curl http://127.0.0.1:8710/api/dcp/v1/models
curl http://127.0.0.1:8710/api/dcp/v1/algorithms
```

---

## 脚本说明

| 脚本 | 功能 |
|------|------|
| `scripts/build_base_image.sh` | 构建 Conan 版构建基础镜像 `dcp-build-base:20.04-<arch>`（一次性，固化工具链 + Conan 依赖缓存）并导出 tar.gz |
| `scripts/build.sh` | 构建 DCP Standalone 镜像 `dcp-standalone:latest` |
| `scripts/build-from-zips.sh` | 扫描 `./plugin_zips/*.zip`，构建插件镜像，生成 `docker-compose.yml` |
| `scripts/plugin-entrypoint.sh` | 插件容器入口脚本：读取 plugin.yaml/model_info.json，启动 dcp_model_manager（ZIP 算法包）或 dcp_plugin_host（源码插件） |
| `scripts/package.sh` | 导出主程序镜像为可分发的 tar.gz 包，含 `plugin_zips/` 目录 |
| `scripts/install.sh` | 从分发包或本地镜像一键安装部署。分发包模式自动解包→加载镜像→复制预置 ZIP→启动容器 |
| `scripts/dcp-ctl.sh` | 运维脚本模板（install.sh 时通过 envsubst 实例化） |

---

## build_base_image.sh — 准备离线基础镜像

构建包含完整编译工具链和预编译依赖的基础镜像：

```bash
# 构建并导出
./docker/scripts/build_base_image.sh

# 输出文件（docker/images/ 目录下）：
#   dcp-build-base-20.04-amd64.tar.gz     # x86_64
#   dcp-build-base-20.04-arm64.tar.gz     # arm64
```

镜像内容：
- **系统工具**：g++、cmake、ninja、python3、unzip
- **Conan 2 + 依赖缓存**：`pip install conan`，预编译全部依赖到 `/root/.conan2`（brpc、protobuf、gflags、yaml-cpp、OpenSSL、leveldb、zlib、nlohmann_json）
- **用途**：构建器缓存层，一次构建多次复用；离线环境加载此镜像后构建 DCP 不联网、不重新编译依赖（`--build=missing` 命中 cache）

> **首次构建需联网**：Conan 从 ConanCenter 拉取源码并编译依赖，耗时较长。导出 tar.gz 后离线环境 `docker load` 复用。依赖声明（conanfile.py、conan/profiles、conan/recipes）变更才需重建此镜像。
>
> **arm64 镜像说明**：arm64 版本可在 x86_64 宿主机上通过 QEMU 交叉编译（`docker build --platform linux/arm64`），耗时较长。有 arm64 原生机器时直接执行脚本即可。

---

## build.sh — 构建 DCP 主程序镜像

```bash
# 默认构建（自动检测架构，使用 dcp-build-base:20.04-<arch>）
./docker/scripts/build.sh

# 指定标签
./docker/scripts/build.sh --tag dcp-standalone:v1.0.0

# 全量重新构建
./docker/scripts/build.sh --no-cache
```

自动检测架构并加载所需基础镜像：
- `ubuntu:20.04` — 从 `docker/images/ubuntu-20.04-<arch>.tar.gz` 离线加载
- `dcp-build-base:20.04-<arch>` — 从 `docker/images/dcp-build-base-20.04-<arch>.tar.gz` 离线加载；不可用时首次在线构建（Conan 拉取并编译依赖，耗时较长）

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
6. 如果存在 `plugins/<name>/CMakeLists.txt`，则从源码编译插件 .so 文件，覆盖 ZIP 内同名文件

**ZIP 插件包要求**：
- 必须包含 `model_info.json`（至少含 `name`、`version`、`function` 字段）
- 必须包含算法 `.so` 文件（由 `model_info.json` 的 `dynamic_link_lib_name` 或 `plugin.yaml` 的 `library` 指定）

**ZIP 内结构示例**：
```
bellhop.zip
├── plugin.yaml              # 插件清单
├── model_info.json          # 模型元信息
└── lib/
    └── libbellhop_model.so  # 算法动态库
```

---

## 插件自注册流程

```
PluginHost 容器启动
  │
  ├─ 1. plugin-entrypoint.sh 读取 plugin.yaml（或 model_info.json）
  ├─ 2. 读取 model_info.json，SHA256 → model_id（12 位 hex）
  ├─ 3. 启动 brpc Server，监听 DCP_PLUGIN_PORT（默认 8721）
  ├─ 4. 读取 dcp.yaml 中 standalone.port → WORKER_ENDPOINT
  ├─ 5. 向 Worker 发送 RegisterModel(plugin_id, port, functions) RPC（重试最多 5 次）
  │
  ▼
Worker (PluginRegService)
  ├─ 6. Handshake — 反向 RPC 回调 PluginHost 验证可达性（重试最多 10 次）
  ├─ 7. PluginRegistry::Register — 存储 plugin_id → port 映射
  ├─ 8. PluginMetaStore::Register — 存储 plugin_id → modelInfoJson 映射
  │
  ▼
请求路由
  HTTP POST /api/dcp/v1/jobs/calculate {"algorithm": "bellhop-tl", "input_payload": "{...}"}
  → MasterServiceImpl → JobDispatcher → WorkerComponent（JobExecutor）
  → WorkerComponent::FindPluginByFunction("bellhop-tl") → plugin_id
  → WorkerComponent::Execute(plugin_id, "bellhop-tl", payload)
  → brpc Channel → PluginHost:port
```

---

## Dockerfile 架构

### 镜像层次

```
ubuntu:20.04 （基础系统）
  │
  └── dcp-build-base:20.04-<arch> （编译基础：工具链 + 预编译依赖）
        │
        ├── dcp-standalone:latest （Standalone 镜像）
        │     2 阶段构建：Stage 1 编译 → Stage 2 最小运行时（~150MB）
        │
        └── dcp-model-<name>:<version> （插件镜像，每个 ZIP 对应一个）
              包含 dcp_model_manager + 插件 .so + model_info.json
```

### 为什么 2 阶段（Standalone）？

- **Stage 1** 继承 `dcp-build-base`（含全部编译工具和预编译依赖），只编译 DCP 源码
- **Stage 2** 只复制运行时文件（二进制 + `ldd` 收集的依赖库），最终镜像 ~150MB

### 为什么插件独立镜像？

- 每个插件独立部署、独立扩缩、独立更新
- 新增插件只需放入 ZIP + 重新 `build-from-zips.sh`，无需重建 Master
- 插件故障不互相影响（进程隔离）

### 离线镜像层级

```
ubuntu:20.04 (基础系统)
  └── dcp-build-base (编译工具链 + 预编译依赖)
        ├── dcp-standalone (Standalone 镜像)
        └── dcp-model-<name> (插件容器，每个 ZIP 对应一个)
```

离线环境部署时按需加载：

| 模式 | 所需镜像 |
|------|----------|
| 单容器 | `ubuntu` → `build-base` → `standalone` |
| 多容器（docker-compose） | `ubuntu` → `build-base` → `standalone` + `model-*` (N 个) |

所有镜像同时提供 `amd64` 和 `arm64` 版本，从 `docker/images/` 离线加载。

---

## Master 容器目录结构

```
/opt/dcp/
├── bin/
│   ├── dcp_standalone         # 主程序（Master + Worker 组件）
│   └── dcp_model_manager      # ZIP 算法包宿主（运行 ZIP 插件进程）
├── lib/
│   ├── libbrpc.so
│   ├── libssl.so.3 / libcrypto.so.3
│   ├── libprotobuf.so.32
│   └── libyaml-cpp.so.0.8
├── conf/dcp.yaml              # 配置文件
├── plugins/                   # 本地插件目录（dlopen 模式，可选）
├── plugin_zips/               # ZIP 包目录（可选，启动时解压到 plugins/）
└── logs/                      # 日志（VOLUME）
```

## 插件容器目录结构

```
/opt/dcp/
├── bin/
│   ├── dcp_model_manager        # ZIP 算法包宿主（brpc Server）
│   └── plugin-entrypoint.sh   # 启动脚本
├── lib/                       # 运行时依赖库
│   ├── libbrpc.so
│   └── libprotobuf.so.32
└── plugins/model/
    ├── plugin.yaml            # 插件清单（library 指向算法 .so）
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
| `./plugins` | `/opt/dcp/plugins` | `rw`（可选，dlopen 模式使用） |
| `./plugin_zips` | `/opt/dcp/plugin_zips` | `rw`（可选，ZIP 自动解压） |
| `dcp-logs` | `/opt/dcp/logs` | `rw` |
| `/etc/localtime` | `/etc/localtime` | `ro` |

### 插件容器

插件容器无需挂载，所有文件打包在镜像中。通过环境变量配置：

| 环境变量 | 默认值 | 说明 |
|----------|--------|------|
| `DCP_PLUGIN_PORT` | `8721` | 插件 brpc 监听端口 |
| `WORKER_ENDPOINT` | `127.0.0.1:8710` | Worker 注册端点（由 `dcp.yaml` 的 `standalone.port` 决定） |

---

## 安装命令

```bash
# 从分发包安装（推荐）
sudo ./install.sh dcp-standalone-docker-1.0.0-amd64.tar.gz --start

# 预置插件 ZIP 后安装
cp my-plugin.zip plugin_zips/
sudo ./install.sh --start

# 从本地镜像安装
sudo ./install.sh --from-image dcp-standalone:latest-amd64 --start
```

---

## 运维命令

安装后通过 `dcp-ctl`（由 `install.sh` 生成并软链到 `/usr/local/bin/`）管理：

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

## 配置

`dcp.yaml` 配置文件结构：

```yaml
master:
  port: 8710                    # Master HTTP/RPC 端口
  channel:
    connect_timeout_ms: 3000    # 连接超时
    timeout_ms: 120000          # RPC 超时
    max_retry: 3                # 最大重试次数
  calculate_timeout_ms: 120000  # 同步计算超时
  max_completed_jobs: 100       # 最大已缓存作业数

worker:
  master_address: "127.0.0.1:8710"
  endpoint: "127.0.0.1:8720"
  max_concurrency: 4

standalone:
  port: 8710                    # Standalone 端口（PluginHost 读此字段自注册）
  max_completed_jobs: 100

logging:
  level: "INFO"
  dir: "./logs"
```

---

## 目录说明

```
docker/
├── Dockerfile.build-base             # 构建基础镜像（工具链 + 预编译依赖）
├── Dockerfile.plugin                 # 插件容器镜像（ZIP → 镜像，2 阶段）
├── Dockerfile.standalone             # Standalone 镜像（2 阶段，零 apt）
├── docker-compose.standalone.yml     # 单容器 Compose 模板
├── images/                           # 离线 Docker 镜像包（amd64 / arm64 双架构）
│   ├── ubuntu-20.04-{amd64,arm64}.tar.gz         # 基础系统镜像
│   ├── dcp-build-base-20.04-{amd64,arm64}.tar.gz # 编译基础镜像
│   ├── dcp-standalone-latest-{amd64,arm64}.tar.gz # Standalone 镜像
│   └── dcp-model-*-{amd64,arm64}.tar.gz           # 插件镜像（含 Demo + RAM）
├── scripts/                          # 构建/部署脚本
│   ├── build.sh                      # 构建 Standalone 镜像
│   ├── build_base_image.sh           # 构建离线基础镜像
│   ├── build-from-zips.sh            # 批量构建插件镜像 + 生成 docker-compose.yml
│   ├── install.sh                    # 一键安装部署
│   ├── package.sh                    # 镜像分发包导出
│   ├── plugin-entrypoint.sh          # 插件容器入口
│   └── dcp-ctl.sh                    # 运维脚本模板
├── README.md                         # 本文件
└── INSTALL.txt                       # 完整部署指南
```
