# standalone — 单机模式

单机模式复用 `MasterServiceImpl` 业务逻辑，将 Master（调度）与 Worker（执行路由）合并为单一进程，
支持两种插件执行路径：dlopen 本地加载和 PluginHost 外部进程。

## 架构

```
StandaloneApp
  ├── MasterServiceImpl（复用：与分布式相同业务逻辑）
  │     └── WorkerComponentExecutor（适配器）
  │           └── WorkerComponent
  │                 ├── ModelRegistry（路由表：model_id → port）
  │                 ├── PluginMetaStore（模型元数据，供 ListModels 查询）
  │                 ├── PluginRegService（接收 PluginHost 注册的 RPC 端点）
  │                 └── ChannelPool（缓存的 brpc Channel，按端口索引）
  ├── PluginRuntimeDylib（dlopen 加载插件，本地调试用）
  ├── PluginWatcher（文件系统热加载监控）
  └── brpc::Server（HTTP + RPC，同端口复用）
```

### 两种执行路径

| 路径 | 场景 | 通信方式 |
|------|------|----------|
| **PluginHost 外部进程** | 生产部署 / ZIP 插件 | brpc RPC（PluginRegService 注册 → WorkerComponent 路由） |
| **PluginRuntimeDylib** | 本地开发 / 调试 | dlopen 进程内加载（由 PluginRuntimeDylib 管理） |

### 插件自注册流程

```
PluginHost 容器/进程启动
  │
  ├─ 1. 读取 model_info.json，SHA256 → model_id（12 位 hex）
  ├─ 2. 读取 dcp.yaml 中 standalone.port，确定注册端点
  ├─ 3. 向 PluginRegService 发送 RegisterModel(model_id, port, functions) RPC
  │
  ▼
PluginRegService
  ├─ 4. Handshake — 反向 RPC 回调 PluginHost 验证可达性
  ├─ 5. ModelRegistry::Register — 存储 model_id → port 映射
  ├─ 6. PluginMetaStore::Register — 存储 model_id → modelInfoJson 映射
  │
  ▼
请求路由
  HTTP POST /api/dcp/v1/jobs/calculate {"algorithm": "demo_model-tl"}
  → MasterServiceImpl → WorkerComponentExecutor
  → WorkerComponent::FindModelByFunction("demo_model-tl") → model_id
  → WorkerComponent::Execute(model_id) → brpc Channel → PluginHost:port
```

## 与分布式模式的对比

| | 分布式 | 单机 |
|------|--------|------|
| 进程数 | 3+（Master + Worker + PluginHost） | 1+（Standalone + 外部 PluginHost） |
| 算法执行 | Master → Worker brpc → PluginHost brpc | Standalone → PluginHost brpc（或 dlopen 本地） |
| 部署复杂度 | 高 | 低 |
| 横向扩展 | 支持（多 Worker） | 不支持 |
| 插件注册 | Worker 通过 workers.list 命名服务 | PluginHost 通过 RegisterModel RPC 自注册 |
| 适用场景 | 生产环境 | 开发测试 / 轻量部署 / Docker 部署 |

## 启动

```bash
# 默认读取 config/dcp.yaml，端口 8710
dcp_standalone

# 指定配置文件
dcp_standalone --config=/path/to/dcp.yaml
```

## 环境要求

Standalone 启动时自动执行以下操作：
1. **解压 ZIP 插件**：扫描 `./plugin_zips/*.zip`，调用 `ExtractPluginZipsForStartup` 解压到 `./plugins/`
2. **加载 dlopen 插件**：通过 `PluginRuntimeDylib::LoadFromDirectory("./plugins/")` 加载本地插件
3. **扫描 ZIP 元数据**：通过 `ScanPluginZipsMetadata` 将所有 ZIP 的 `model_info.json` 注册到 `PluginMetaStore`
4. **启动 RPC 服务**：brpc Server 同时提供 HTTP API 和 PluginRegService

目录布局（运行时工作目录）：
```
./
├── config/dcp.yaml          # 配置文件（PluginHost 通过 kDcpConfigPaths 发现）
├── plugins/                 # 插件目录（dlopen 模式 / ZIP 解压目标）
│   └── <plugin_id>/
│       ├── plugin.yaml
│       ├── model_info.json
│       └── lib/*.so
├── plugin_zips/             # ZIP 插件包（启动时自动解压到 plugins/）
├── libexec/dcp_PluginHost   # PluginHost 二进制（外部进程模式需要）
└── lib/                     # 共享库依赖
```

## 新增算法

算法通过以下方式之一接入：

1. **ZIP 插件包**（推荐）：将 `plugin.yaml` + `model_info.json` + `lib/*.so` 打包为 ZIP，
   放入 `plugin_zips/` 目录，启动时自动解压。PluginHost 进程启动后自动注册。
2. **dlopen 本地加载**：插件目录放入 `plugins/`，由 `PluginRuntimeDylib` 加载。
3. **静态注册**：通过 `AlgorithmRegistry::Register()` 在编译时注册（向后兼容）。

## 文件清单

| 文件 | 职责 |
|------|------|
| `StandaloneApp.h/cpp` | 应用生命周期：组装所有组件，管理 brpc Server 启停 |
| `StandaloneMain.cpp` | 入口：解析 `--config` → 加载 AppConfig → 创建 StandaloneApp → RunUntilAskedToQuit |
| `ModelRegistry.h/cpp` | 线程安全路由表：model_id → port + function → model_id 反向索引 |
| `PluginRegService.h/cpp` | 接收 PluginHost 的 RegisterModel / UnregisterModel RPC，含 Handshake 验证 |
| `WorkerComponent.h/cpp` | Worker 角色：模型查询、执行路由、Channel 池管理 |
| `WorkerComponentExecutor.h/cpp` | JobExecutor 适配器：将 MasterServiceImpl 的执行请求转换为 WorkerComponent 调用 |

## 依赖

- `dcp_master_core` — 复用 `MasterServiceImpl`、`JobExecutor` 接口
- `dcp_common` — `PluginRuntimeDylib`、`PluginMetaStore`、`PluginManifest`、`PluginWatcher`、日志等
