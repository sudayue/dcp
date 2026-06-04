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
| **Model A（独立进程）** | Worker 通过 `posix_spawn` 拉起可执行文件，brpc 通信 | 生产环境，进程隔离 |
| **Model B（.so 动态库）** | `PluginRuntimeDylib` dlopen 加载 `.so`，或 `PluginHost` 进程外 dlopen | 单机/低延迟场景 |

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
| `PluginServiceBase` | `common/plugin/PluginServiceBase.h` | 插件服务基类：内置 Handshake/HealthCheck，子类仅实现 Execute() |
| `PluginMainHelper` | `common/plugin/PluginMainHelper.h` | 插件入口辅助：`RunPluginMain<T>()` 封装 manifest 加载→brpc 注册→动态端口→通知父进程 |
| `PluginManifest` | `common/plugin/PluginManifest.h` | 解析 `plugin.yaml` |
| `PluginProcessLauncher` | `common/plugin/PluginProcessLauncher.h` | `posix_spawn` 拉起插件进程 |
| `PluginRuntimeManager` | `common/plugin/PluginRuntimeManager.h` | 插件进程生命周期、按 algorithm 路由 Execute |
| `PluginWatcher` | `common/plugin/PluginWatcher.h` | inotify 监控 `plugin_zips/` 和 `plugins/` 目录，支持热添加/热删除 |
| `GenericDylibPlugin` | `common/plugin/GenericDylibPlugin.h` | Model B 通用 wrapper，通过 `model_info.json` 零代码适配预编译 .so |
| `ExtractAndPreparePlugin` | `common/plugin/PluginUtils.h` | ZIP 解压 + `plugin.yaml` 自动生成 |
| `AlgorithmRegistry` | `common/algorithm/AlgorithmRegistry.h` | Standalone 模式静态算法注册表 |

### ZIP 插件包加载

支持两种方式加载 ZIP 格式插件包：

**自动扫描（启动时 + 运行时热添加）**

`PluginWatcher` 通过 inotify 监控 `plugin_zips/` 目录：

1. Worker/Standalone 启动时，扫描 `plugin_zips/` 下的 `.zip` 文件
2. 对每个 `.zip`：调用 `ExtractAndPreparePlugin()` 解压 → 生成 `plugin.yaml` → 放入 `plugins/` 目录
3. `PluginRuntimeManager` 检测到新插件目录后，拉起插件进程并完成 Handshake
4. 运行时往 `plugin_zips/` 放入新 `.zip`，inotify 检测到 `IN_CLOSE_WRITE` 事件后自动触发加载（热添加）

**HTTP 手动加载**

通过 `POST /api/dcp/v1/plugins/load` 接口，传入 zip 包绝对路径：

1. Master 接收 zip 路径
2. 调用 `ExtractAndPreparePlugin()` 解压并生成 `plugin.yaml`
3. 调用 `PluginRuntime::LoadPlugin()` 加载
4. 算法自动注册到可用列表

两种方式最终都通过 `ExtractAndPreparePlugin()` 完成：读取 `model_info.json` → 解压到 `plugins/` → 生成 `plugin.yaml`（library 指向 `libdcp_generic_plugin.so`）。

> 详见 [plugin-dynamic-api.md](plugin-dynamic-api.md)。

## 3. 插件协议

定义文件：`src/common/proto/plugin_runtime.proto`（package `dcp.plugin.v1`）

### 服务定义

```
service PluginRuntimeService {
    rpc Handshake(PluginHandshakeRequest) returns (PluginHandshakeResponse);
    rpc Execute(PluginExecuteRequest) returns (PluginExecuteResponse);
    rpc HealthCheck(PluginHealthCheckRequest) returns (PluginHealthCheckResponse);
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
3. 拉起插件进程（`posix_spawn`）
4. 通过 brpc 调用 `Handshake`，验证协议版本
5. 注册算法到内部路由表
6. 向 Master 注册（携带 supported_algorithms）

### 作业执行

1. Master 将 `ExecuteJob` 推送到 Worker（通过 `workers.list` 命名服务做负载均衡）
2. Worker 根据 `algorithm` 找到对应插件 runtime
3. Worker 通过 brpc 调用插件 `Execute`
4. 插件返回 `AlgorithmResult`
5. Worker 将结果回传给 Master

## 5. 模块库依赖

```
dcp_common (静态库，Proto + 模型 + 插件运行时)
├── dcp_master_core → dcp_master (可执行文件)
├── dcp_worker_core → dcp_worker (可执行文件)
├── dcp_standalone_core → dcp_standalone (可执行文件)
└── plugin .so (Model B 插件动态库)
```

关键约束：
- Worker 不直接链接算法实现
- Master 不感知插件内部实现
- 插件协议改动通过 `plugin_runtime.proto` 管理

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

- 旧 `PluginLoader + DcpPluginApi + .so` 模型已移除
- gflags 已全面迁移到 YAML 配置（`config/dcp.yaml`）
- 当前唯一 CLI 参数：`--config=<path>`
- 所有 Worker 均支持全量算法，`workers.list` 为唯一 Worker 命名服务文件

## 相关文档

- [source-modules.md](source-modules.md) — 源码模块与关键类
- [config-reference.md](config-reference.md) — YAML 配置参考
- [developer-guide.md](developer-guide.md) — 开发者指南
- [user-guide.md](user-guide.md) — 用户使用指南
