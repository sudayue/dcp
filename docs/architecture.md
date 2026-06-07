# DCP 系统架构

## 1. 总体结构

```
Client --HTTP--> Master --brpc--> Worker --brpc--> Plugin Process
```

### 三层进程

| 进程 | 职责 |
|------|------|
| **Master**（`dcp_master`） | 接收 HTTP 请求，管理作业生命周期，根据算法选择 Worker，维护 `workers.list` 命名服务 |
| **Worker**（`dcp_worker`） | 扫描插件包目录，拉起插件子进程，通过 Handshake 建立 `algorithm → plugin runtime` 映射，接收 Master 下发的 `ExecuteJob` 并转发给插件执行 |
| **Plugin Process** | 独立 brpc 进程，实现 `PluginRuntimeService`（Handshake / Execute / HealthCheck），封装具体算法 |
| **Standalone**（`dcp_standalone`） | 单机模式，复用 `MasterServiceImpl` + `LocalJobExecutor`，算法通过 `PluginRuntimeDylib` dlopen 加载或 `AlgorithmRegistry` 静态注册，无 RPC 开销 |

## 2. 插件系统

### 两种插件模型

| 模型 | 加载方式 | 适用场景 |
|------|----------|----------|
| **Model A（独立进程）** | Worker 通过 `posix_spawn` 拉起可执行文件（插件继承 `PluginServiceBase`），brpc 通信 | 生产环境，进程隔离，跨语言插件 |
| **Model B（.so 动态库）** | **进程内**：`PluginRuntimeDylib` dlopen 加载 `.so`，直接调用 `IPlugin` 接口；**出进程**：`PluginHost` 进程外 dlopen，通过 `PluginHostService` 桥接 brpc RPC | 单机/低延迟场景，或预编译 .so 通过 `GenericDylibPlugin` + `model_info.json` 零代码适配 |

### 插件运行时抽象

`PluginRuntime`（`common/plugin/PluginRuntime.h`）定义统一抽象接口，两种实现：

| 实现 | 位置 | 用途 |
|------|------|------|
| `PluginRuntimeDylib` | `common/plugin/runtime/` | Standalone 模式，进程内 dlopen 加载 |
| `PluginRuntimeManager` | `worker/` | 分布式 Worker 模式，管理 Model A 子进程 + Model B PluginHost |

### 插件包结构

```
plugins/<name>/
├── plugin.yaml       # 插件清单
└── bin/
    └── dcp_plugin_<name>   # Model A 可执行文件
```

### 核心组件

| 组件 | 路径 | 职责 |
|------|------|------|
| `PluginManifest` | `common/plugin/PluginManifest.h` | 解析 `plugin.yaml`，计算 `calc_function_name` |
| `PluginMainHelper` | `common/plugin/PluginMainHelper.h` | 插件入口辅助：`RunPluginMain<T>()` 封装 manifest 加载→brpc 注册→动态端口→通知父进程 |
| `PluginRuntime` | `common/plugin/PluginRuntime.h` | 插件运行时抽象接口，定义 LoadPlugin / Execute / UnloadPlugin |
| `PluginRuntimeDylib` | `common/plugin/runtime/PluginRuntimeDylib.h` | `PluginRuntime` 的 dlopen 实现，进程内加载 Model B .so（Standalone 模式） |
| `PluginHostService` | `common/plugin/host/PluginHostService.h` | Model B 出进程宿主：桥接 brpc `PluginRuntimeService` RPC 到 `IPlugin` |
| `GenericDylibPlugin` | `common/plugin/GenericDylibPlugin.h` | Model B 通用 wrapper，通过 `model_info.json` 零代码适配预编译 .so |
| `IPlugin` | `common/plugin/IPlugin.h` | 插件接口定义（Model B 插件实现此接口） |
| `PluginProcessLauncher` | `worker/PluginProcessLauncher.h` | `posix_spawn` 拉起 Model A 插件进程 |
| `PluginRuntimeManager` | `worker/PluginRuntimeManager.h` | 插件进程生命周期、按 plugin_id/algorithm 路由 Execute、重试与健康恢复 |
| `PluginWatcher` | `common/plugin/PluginWatcher.h` | inotify 监控 `plugin_zips/` 和 `plugins/` 目录，支持热添加/热删除 |
| `PluginMetaStore` | `common/plugin/PluginMetaStore.h` | ZIP 插件元数据存储（plugin_id → model_info.json + catalog id） |
| `PluginUtils` | `common/plugin/PluginUtils.h` | ZIP 解压 + `plugin.yaml` 自动生成 + model_id 计算 |
| `BenchmarkCatalog` | `common/plugin/BenchmarkCatalog.h` | 解析 PROPOGATION.json / REVERBERATION.json 等 catalog 文件，6 字段联合匹配关联到 ZIP 插件 |
| `PluginRegService` | `standalone/PluginRegService.h` | 接收 PluginHost 的 RegisterModel / UnregisterModel RPC，含 Handshake 验证 |
| `ModelRegistry` | `standalone/ModelRegistry.h` | 线程安全路由表：plugin_id → port + function → plugin_id 反向索引 |
| `WorkerComponent` | `standalone/WorkerComponent.h` | Worker 角色组件：整合 ModelRegistry + PluginRegService + ChannelPool + BenchmarkCatalog 匹配 |
| `AlgorithmRegistry` | `common/algorithm/AlgorithmRegistry.h` | Standalone 模式静态算法注册表 |

### ZIP 插件包加载

**自动扫描（启动时 + 运行时热添加）**

`PluginWatcher` 通过 inotify 监控 `plugin_zips/` 目录：

1. Worker/Standalone 启动时，扫描 `plugin_zips/` 下的 `.zip` 文件
2. 对每个 `.zip`：调用 `ExtractAndPreparePlugin()` 解压 → 生成 `plugin.yaml` → 放入 `plugins/` 目录
3. `PluginRuntimeManager` 检测到新插件目录后，拉起插件进程并完成 Handshake
4. 运行时往 `plugin_zips/` 放入新 `.zip`，inotify 检测到 `IN_CLOSE_WRITE` 事件后自动触发加载（热添加）

**BenchmarkCatalog 匹配**

`BenchmarkCatalog` 解析 `plugin_zips/` 下的 PROPOGATION.json / REVERBERATION.json 等 catalog 文件，
通过 6 字段（name / model_version / function_type / theory / institution / operating_system）
联合匹配将 catalog `models[].id` 关联到 ZIP 插件的 `plugin_id`，
匹配到的 `id` 存入 `PluginMetaStore`，供调度层按 `id` 路由作业。

两种方式最终都通过 `ExtractAndPreparePlugin()` 完成：读取 `model_info.json` → 解压到 `plugins/` → 生成 `plugin.yaml`（library 指向 `libdcp_generic_plugin.so`）。

> 详见 [plugin-dynamic-api.md](plugin-dynamic-api.md)。

## 3. 插件协议

定义文件：
- `src/common/proto/plugin_runtime.proto`（package `dcp.plugin.v1`）— Worker ↔ Plugin Process 执行协议
- `src/common/proto/plugin_registry.proto`（package `dcp.standalone.v1`）— Plugin → Worker 注册协议（Standalone 模式）

### 服务定义

```
// plugin_runtime.proto — Worker ↔ Plugin 执行协议
service PluginRuntimeService {
    rpc Handshake(PluginHandshakeRequest) returns (PluginHandshakeResponse);
    rpc Execute(PluginExecuteRequest) returns (PluginExecuteResponse);
    rpc HealthCheck(PluginHealthCheckRequest) returns (PluginHealthCheckResponse);
}

// plugin_registry.proto — Plugin → Worker 注册协议（Standalone 模式）
service ModelRegistryService {
    rpc RegisterModel(RegisterModelRequest) returns (RegisterModelResponse);
    rpc UnregisterModel(UnregisterModelRequest) returns (UnregisterModelResponse);
}
```

### Execute 请求

| 字段 | 类型 | 说明 |
|------|------|------|
| `request_id` | string | 请求 ID |
| `algorithm` | string | 算法名 |
| `payload_json` | string | 算法载荷（JSON 原文） |
| `timeout_ms` | int32 | 超时（毫秒） |

### Execute 响应

| 字段 | 类型 | 说明 |
|------|------|------|
| `code` | int32 | 错误码（0=成功） |
| `message` | string | 状态描述 |
| `result` | AlgorithmResult | 算法结果（`bytes result = 1`） |

### 错误码

定义在 `PluginConstants.h`：

| 常量 | 值 | 含义 |
|------|----|------|
| `kPluginErrorOk` | 0 | 成功 |
| `kPluginErrorBusinessError` | 2001 | 算法执行失败 |
| `kPluginErrorProtocolMismatch` | 4001 | Handshake 协议版本不匹配 |
| `kPluginErrorUnknownAlgorithm` | 4004 | 未知算法 |
| `kPluginErrorTransportError` | 7001 | 传输层错误 |

## 4. 运行流程

### Worker 启动

1. 扫描 `plugin_dir` 下的插件包子目录
2. 读取每个插件包的 `plugin.yaml`
3. 对 Model A 插件：`posix_spawn` 拉起插件进程，通过 brpc 通信
4. 对 Model B 插件：`PluginHost` 进程外 dlopen 加载 .so，通过 `PluginHostService` 桥接 brpc
5. 验证 `protocol_version` 一致性
6. 注册算法到内部路由表
7. 向 Master 注册（携带 supported_algorithms）

### 作业执行

**分布式模式**：
1. Master 将 `ExecuteJob` 推送到 Worker（通过 `workers.list` 命名服务做负载均衡）
2. Worker 根据 `plugin_id` 找到对应插件 runtime
3. Worker `PluginRuntimeManager` 通过 brpc 调用插件 `Execute`
4. 插件返回 `AlgorithmResult`
5. Worker 将结果回传给 Master

**单机模式（Standalone）**：
1. `MasterServiceImpl` 接收 HTTP 请求
2. `JobDispatcher` 通过 `WorkerComponentExecutor` 分发
3. `WorkerComponentExecutor` 调用 `WorkerComponent::Execute(plugin_id, payload)`
4. `WorkerComponent` 通过 `ModelRegistry` 查找 plugin_id → port
5. 通过 brpc Channel 调用 `PluginHost:port` 执行算法
6. 或回退到 `LocalJobExecutor` → `PluginRuntimeDylib` 进程内 dlopen 调用 `IPlugin::Execute()`

## 5. 模块库依赖

```
dcp_common (静态库，Proto + 模型 + 插件运行时 + 执行器)
├── dcp_master_core → dcp_master (可执行文件)
├── dcp_worker_core → dcp_worker (可执行文件)
├── dcp_standalone_core → dcp_standalone (可执行文件，算法通过 dlopen 加载)
├── dcp_generic_plugin (Model B 通用动态库，链接 GenericDylibPlugin)
├── dcp_plugin_host (Model B 出进程宿主，链接 PluginHostService)
└── dcp_bellhop_plugin (Model A 独立插件动态库，继承 PluginServiceBase)
```

关键约束：
- Worker 不直接链接算法实现
- Master 不感知插件内部实现
- 插件协议改动通过 `plugin_runtime.proto` 管理
- 所有 Proto 文件在 `src/common/proto/` 由 `dcp_common` 统一编译，避免重复符号
- Standalone 通过 `PluginRuntimeDylib` 在进程内执行算法，无 RPC 开销；同时也可通过 `WorkerComponent` 加载 Model A/B 插件进程

## 6. 目录约定

```
src/
├── common/      # dcp_common：Proto、模型、插件运行时
├── master/      # Master 服务
├── worker/      # Worker 服务
└── standalone/  # 单机模式入口
```

运行时插件目录：

```
build/debug/plugins/
└── bellhop/
    ├── plugin.yaml
    └── bin/
        └── dcp_plugin_bellhop
```

## 7. 当前状态

- **插件协议 v2**：Handshake 语义已合并到 `plugin.yaml` 的 `protocol_version` 字段，不再需要独立 Handshake RPC 协商
- **ZIP 插件加载**：支持启动时自动扫描 `plugin_zips/`，inotify 热添加
- **热加载**：`PluginWatcher` 基于 inotify 监控插件目录，支持 ZIP 热添加和目录热删除
- **插件元数据**：`PluginMetaStore` 存储 `model_info.json` 元数据，`GET /api/dcp/v1/models` 可查询
- **Catalog 匹配**：`BenchmarkCatalog` 解析 PROPOGATION.json / REVERBERATION.json 等评测目录，6 字段联合匹配关联 catalog id 到 ZIP 插件
- **插件自注册**：Standalone 模式通过 `plugin_registry.proto` 的 `ModelRegistryService` 协议，PluginHost 启动后自动向 Standalone 注册（`RegisterModel` RPC）
- **作业路由**：通过 `plugin_id`（SHA256 12 位 hex）或 catalog `id` 指定目标模型，不再使用 `algorithm` 字段路由
- **gflags 已全面迁移到 YAML 配置**（`config/dcp.yaml`），当前唯一 CLI 参数：`--config=<path>`
- **所有 Worker 均支持全量算法**，`workers.list` 为唯一 Worker 命名服务文件
- 旧 `PluginLoader + DcpPluginApi + .so` 模型已移除，由 `GenericDylibPlugin` + `PluginRuntimeDylib` + `PluginHost` 取代
- 旧的 HTTP 插件管理 API（`POST /api/dcp/v1/plugins/load` 等）已移除，插件注册改为进程自注册方式

## 相关文档

- [source-modules.md](source-modules.md) — 源码模块与关键类
- [config-reference.md](config-reference.md) — YAML 配置参考
- [developer-guide.md](developer-guide.md) — 开发者指南
- [user-guide.md](user-guide.md) — 用户使用指南
