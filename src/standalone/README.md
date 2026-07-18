# standalone — 单机模式

单机模式复用 `JobManager` 业务逻辑，将 Master（调度）与 Worker（执行路由）合并为单一进程，
插件通过 `dcp_model_manager` 或 `dcp_plugin_host` 外部进程加载并以 RegisterPlugin RPC 自注册，随后主动续租。

## 架构

```
StandaloneApp
  ├── JobManager（复用：与分布式相同业务逻辑）
  │     ├── JobDispatcher ──> ExecutionPort
  │     ├── ModelIndex
  │     └── PluginAvailabilityView
  ├── WorkerComponentAdapter（实现上述三个 Master 应用接口）
  │     └── WorkerComponent
  │           ├── PluginRegistry（实时路由：plugin_id → 插件实例）
  │           ├── PluginMetadataStore（插件展示元数据）
  │           ├── PluginRegService（接收插件进程注册）
  │           └── ChannelPool（缓存插件进程的 brpc Channel）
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
  ├─ 1. 确定 plugin_id；ModelManager 同时读取 model_info.json 和 PROPOGATION.json 中的 Model ID
  ├─ 2. 读取 dcp.yaml 中 standalone.port，确定注册端点
  ├─ 3. 向 PluginRegService 发送 RegisterPlugin(route_key, plugin_id, instance_id, rpc_endpoint) RPC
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
  → JobManager → JobDispatcher → WorkerComponentAdapter（ExecutionPort）
  → WorkerComponent::Execute(plugin_id, payload) → PluginRegistry::FindRoute → port
  → brpc Channel → PluginHost:port
```

## 与分布式模式的对比

| | 分布式 | 单机 |
|------|--------|------|
| 进程数 | 3+（Master + Worker + PluginHost） | 1+（Standalone + 外部 PluginHost） |
| 算法执行 | Master → Worker brpc → PluginHost brpc | Standalone → PluginHost brpc |
| 部署复杂度 | 高 | 低 |
| 横向扩展 | 支持（多 Worker） | 不支持 |
| 插件注册 | Worker 向 Master 控制端口注册并上报快照 | PluginHost 通过 RegisterPlugin RPC 自注册并主动续租 |
| 适用场景 | 生产环境 | 开发测试 / 轻量部署 / Docker 部署 |

## 启动

```bash
# 默认读取 config/dcp.yaml，端口 8710
dcp_standalone

# 指定配置文件
dcp_standalone --config=/path/to/dcp.yaml
```

## 环境要求

Standalone 启动时只装配 Master/Worker 组件并启动 HTTP API 与 PluginRegService。
它不扫描、不解压也不拉起插件；`dcp_model_manager` 或 `dcp_plugin_host` 由部署系统启动后主动注册。

目录布局（运行时工作目录）。源码树 dev 下，启动脚本 `cd runtime/`，C++ 路径常量
均为 `./` 前缀，解析到 `runtime/` 子树：
```
runtime/
├── config → ../config          # 符号链接，指回仓库根 config/dcp.yaml
├── plugins/                    # 由外部插件进程或部署工具使用的插件资产
├── libexec/dcp_model_manager   # ZIP 算法包宿主
├── libexec/dcp_plugin_host     # IPlugin 动态库宿主
├── lib/                        # 共享库依赖
├── logs/                       # 运行日志
└── dcp_debug/                  # 调试 payload 转储
```
安装环境对应 CWD=`/opt/dcp`，无 `runtime/` 层，目录结构相同（`config/` 在安装侧为 `conf/`）。

## 新增算法

算法通过以下方式接入：

1. **ModelManager 模型包**：外部提供 ZIP 包，包含 `model_info.json` 与模型动态库；
   `dcp_model_manager` 加载后携带 `plugin_id`、Model ID 和模型描述向 Standalone 注册。
2. **PluginHost 插件**：由 `dcp_plugin_host` 加载 `plugin.yaml + IPlugin .so`，只按 `plugin_id` 路由，
   不进入 `ModelIndex`。

## 文件清单

| 文件 | 职责 |
|------|------|
| `StandaloneApp.h/cpp` | 应用生命周期：组装所有组件，管理 brpc Server 启停 |
| `StandaloneMain.cpp` | 入口：解析 `--config` → 加载模块配置 Adapter → 创建 StandaloneApp → RunUntilAskedToQuit |
| `Adapter/WorkerComponentAdapter.h/cpp` | 将 WorkerComponent 适配为三个 Master 应用接口 |
| `../worker/WorkerComponent.h/cpp` | Worker 角色：插件注册、实时查询、执行路由与 Channel 管理 |

## 依赖

- `dcp_master_core` — 复用 `JobManager` 与三个应用接口
- `dcp::config`、`dcp::log`、`dcp::plugin_sdk` — 配置、日志与插件 SDK 头
- `dcp_master_http_protocol`、brpc — 北向协议与服务端类型
