# standalone — 单机模式

单机模式复用 `JobManager` 业务逻辑，将 Master（调度）与 Worker（执行路由）合并为单一进程，
插件通过 PluginHost 外部进程加载并以 RegisterModel RPC 自注册。

## 架构

```
StandaloneApp
  ├── JobManager（复用：与分布式相同业务逻辑）
  │     └── JobDispatcher ──shared_ptr──> WorkerComponent（同时实现 JobExecutor）
  │                 ├── PluginRegistry（路由表：plugin_id → port）
  │                 ├── PluginMetaStore（模型元数据，供 ListModels 查询）
  │                 ├── PluginRegService（接收 PluginHost 注册的 RPC 端点）
  │                 └── ChannelPool（缓存的 brpc Channel，按端口索引）
  └── brpc::Server（HTTP + RPC，同端口复用）
```

### 执行路径

| 路径 | 场景 | 通信方式 |
|------|------|----------|
| **PluginHost 外部进程** | 生产部署 / ZIP 插件 | brpc RPC（PluginRegService 注册 → WorkerComponent 路由） |

### 插件自注册流程

```
PluginHost 容器/进程启动
  │
  ├─ 1. 读取并规范化 model_info.json，SHA256 前 16 字节 → plugin_id（32 个小写十六进制字符）
  ├─ 2. 读取 dcp.yaml 中 standalone.port，确定注册端点
  ├─ 3. 向 PluginRegService 发送 RegisterModel(plugin_id, port, functions) RPC
  │
  ▼
PluginRegService
  ├─ 4. Handshake — 反向 RPC 回调 PluginHost 验证可达性
  ├─ 5. PluginRegistry::Register — 存储 plugin_id → port 映射
  ├─ 6. PluginMetaStore::Register — 存储 plugin_id → modelInfoJson 映射
  │
  ▼
请求路由
  HTTP POST /api/dcp/v1/plugins/0123456789abcdef0123456789abcdef/jobs/calculate {...插件载荷...}
  → JobManager → JobDispatcher → WorkerComponent（JobExecutor 接口）
  → WorkerComponent::Execute("0123456789abcdef0123456789abcdef", payload) → PluginRegistry::FindPort → port
  → brpc Channel → PluginHost:port
```

## 与分布式模式的对比

| | 分布式 | 单机 |
|------|--------|------|
| 进程数 | 3+（Master + Worker + PluginHost） | 1+（Standalone + 外部 PluginHost） |
| 算法执行 | Master → Worker brpc → PluginHost brpc | Standalone → PluginHost brpc |
| 部署复杂度 | 高 | 低 |
| 横向扩展 | 支持（多 Worker） | 不支持 |
| 插件注册 | Worker 向 Master 控制端口注册并上报快照 | PluginHost 通过 RegisterModel RPC 自注册 |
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
2. **扫描 ZIP 元数据**：通过 `ScanPluginZipsMetadata` 将所有 ZIP 的 `model_info.json` 注册到 `PluginMetaStore`
3. **启动 RPC 服务**：brpc Server 同时提供 HTTP API 和 PluginRegService

目录布局（运行时工作目录）。源码树 dev 下，启动脚本 `cd runtime/`，C++ 路径常量
均为 `./` 前缀，解析到 `runtime/` 子树：
```
runtime/
├── config → ../config          # 符号链接，指回仓库根 config/dcp.yaml
├── plugins/                    # 插件扫描目录（kPluginDir；dlopen / ZIP 解压目标）
│   └── <plugin_id>/
│       ├── plugin.yaml
│       ├── model_info.json
│       └── lib/*.so
├── plugin_zips/                # ZIP 插件包（启动时自动解压到 plugins/）
├── libexec/dcp_model_manager   # ZIP 算法包宿主
├── lib/                        # 共享库依赖
├── logs/                       # 运行日志
└── dcp_debug/                  # 调试 payload 转储
```
安装环境对应 CWD=`/opt/dcp`，无 `runtime/` 层，目录结构相同（`config/` 在安装侧为 `conf/`）。

## 新增算法

算法通过以下方式接入：

1. **ZIP 插件包**（推荐）：将 `plugin.yaml` + `model_info.json` + `lib/*.so` 打包为 ZIP，
   放入 `runtime/plugin_zips/` 目录，启动时自动解压。PluginHost 进程启动后自动注册。

## 文件清单

| 文件 | 职责 |
|------|------|
| `StandaloneApp.h/cpp` | 应用生命周期：组装所有组件，管理 brpc Server 启停 |
| `StandaloneMain.cpp` | 入口：解析 `--config` → 加载 AppConfig → 创建 StandaloneApp → RunUntilAskedToQuit |
| `PluginRegistry.h/cpp` | 线程安全路由表：plugin_id → port + function → plugin_id 反向索引 |
| `PluginRegService.h/cpp` | 接收 PluginHost 的 RegisterModel / UnregisterModel RPC，含 Handshake 验证 |
| `WorkerComponent.h/cpp` | Worker 角色：模型查询、执行路由、Channel 池管理；同时实现 JobExecutor 接口，直接注入 JobManager |

## 依赖

- `dcp_master_core` — 复用 `JobManager`、`JobExecutor` 接口
- `dcp::config`、`dcp::log`、`dcp::plugin_sdk` — 配置、日志与插件 SDK 头
- `dcp_master_http_protocol`、brpc — 北向协议与服务端类型
