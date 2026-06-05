# plugin — 插件运行时管理

插件子系统负责管理外部算法插件的生命周期：发现、加载、通信、容错与终止。支持两种运行模式：

- **进程内模式**（`PluginRuntimeDylib`）：dlopen 加载 .so，直接调用 `IPlugin` 接口，无 RPC 开销，供 Standalone 单机部署使用
- **独立进程模式**（`PluginRuntimeManager`，位于 `worker/`）：`posix_spawn` 拉起子进程，通过 brpc 通信，供分布式部署使用

## 架构总览

```
                        ┌───────────────────────────────────────────────┐
                        │              进程（Worker / Standalone）        │
                        │                                               │
  plugin.yaml ──▶ PluginManifest ──▶ PluginRuntime（抽象接口）           │
                        │                  │                             │
                        │    ┌─────────────┼──────────────┐              │
                        │    ▼             ▼              ▼              │
                        │  PluginRuntimeDylib          PluginRuntimeManager
                        │  (进程内 dlopen)             (独立子进程 brpc)    │
                        │    │                             │              │
                        │    │ dlopen/dlsym                │ brpc Channel │
                        │    ▼                             ▼              │
                        │  ┌──────────────┐    ┌──────────────────┐      │
                        │  │ IPlugin (.so) │    │ 插件子进程         │      │
                        │  │              │    │ PluginRuntime    │      │
                        │  │              │    │ Service impl     │      │
                        │  └──────────────┘    └──────────────────┘      │
                        │                                               │
                        │  回退路径（无 .so 时）：                         │
                        │  PluginRuntimeDylib ──▶ AlgorithmRegistry       │
                        └───────────────────────────────────────────────┘
```

## 文件清单

| 文件 | 职责 |
|------|------|
| `PluginManifest.h/cpp` | 插件清单数据结构 + `plugin.yaml` 解析、校验、目录发现、algorithms 预规范化 |
| `PluginConstants.h` | 插件子系统共享常量（协议版本 + 错误码） |
| `PluginRuntime.h` | 插件运行时**抽象接口**（策略模式），定义 LoadPlugin / Execute / UnloadPlugin 等 |
| `PluginRuntimeDylib.h/cpp` | dlopen 进程内运行时（位于 `common/plugin/runtime/`），加载 .so 调用 `IPlugin`，回退到 `AlgorithmRegistry` |
| `PluginRuntimeManager.h/cpp` | 独立进程运行时（位于 `worker/`），子进程生命周期 + brpc 通信 + 自动重启 |
| `PluginProcessLauncher.h/cpp` | 进程拉起/终止/存活检测（位于 `worker/`），`posix_spawn` + 管道协议 |
| `PluginMainHelper.h/cpp` | 插件入口辅助：`RunPluginMain<T>()` 模板 + `AllocateLoopbackPort` 等工具 |
| `IPlugin.h` | 插件接口定义（Model B 插件实现此接口，通过 `DCPCreatePlugin/DCPDestroyPlugin` 管理生命周期） |
| `GenericDylibPlugin.h/cpp` | Model B 通用 wrapper，通过 `model_info.json` 零代码适配预编译 .so |
| `PluginHostService.h/cpp` | Model B 出进程宿主（位于 `common/plugin/host/`），桥接 brpc RPC 到 `IPlugin` |
| `PluginMetaStore.h/cpp` | ZIP 插件元数据存储，model_id → model_info.json，线程安全 |
| `PluginWatcher.h/cpp` | 基于 inotify 的插件目录热加载监控，支持 ZIP 热添加/目录热删除 |
| `PluginUtils.h/cpp` | ZIP 解压、plugin.yaml 自动生成、model_id 计算、算法名推导 |

## 核心类与关系

### PluginRuntime（抽象接口）

```cpp
class PluginRuntime {
public:
    virtual bool LoadFromDirectory(const std::string& pluginRootDir) = 0;
    virtual void StopAll() = 0;
    virtual bool HasAlgorithm(const std::string& algorithm) const = 0;
    virtual std::vector<std::string> ListAlgorithms() const = 0;
    virtual bool Execute(const PluginExecuteRequest* request,
                         PluginExecuteResponse* response) = 0;
    virtual bool LoadPlugin(const std::string& pluginDir, PluginInfo* info = nullptr) = 0;
    virtual bool UnloadPlugin(const std::string& pluginId) = 0;
    virtual std::vector<PluginInfo> ListLoadedPlugins() const = 0;
};
```

两个实现：

| 实现 | 位置 | 场景 | 通信方式 | 进程隔离 |
|------|------|------|----------|----------|
| `PluginRuntimeManager` | `worker/` | 分布式/生产部署 | brpc RPC | ✅ 独立子进程 |
| `PluginRuntimeDylib` | `common/plugin/runtime/` | 单机/开发测试 | dlopen/dlsym → `IPlugin`，回退 `AlgorithmRegistry` | ❌ 同进程 |

调用方（Worker/Standalone）通过 `PluginRuntime*` 指针操作，运行时切换实现。

### PluginManifest（清单模型）

`PluginManifest` 结构体与 `plugin.yaml` 字段一一对应：

```yaml
plugin_id: bellhop              # → manifest.pluginId
plugin_version: "2.0.0"         # → manifest.pluginVersion
protocol_version: 2             # → manifest.protocolVersion
display_name: Bellhop Plugin    # → manifest.displayName
entry: bin/dcp_plugin_bellhop   # → manifest.entry（Model A 可执行文件）
library: lib/libplugin.so       # → manifest.library（Model B .so 文件，与 entry 二选一）
algorithms:                     # → manifest.algorithms
  - bellhop-tl
default_timeout_ms: 120000      # → manifest.defaultTimeoutMs
enabled: true                   # → manifest.enabled
calc_function_name: SolveDemo   # → manifest.calcFunctionName（Model B 入口函数名）
```

**运行时填充字段**（非 YAML 来源）：
- `packageDir`：规范化后的插件包根目录绝对路径
- `entryPath`：entry 解析后的绝对路径，供 `posix_spawn` 使用
- `libraryPath`：library 解析后的绝对路径，供 dlopen 使用
- `algorithms`：加载后自动执行 `NormalizeAlgorithms`（去空、排序、去重）

### PluginRuntimeDylib（进程内运行时）

扫描插件目录中的 `plugin.yaml`，对含 `library` 字段的包 dlopen 其 .so 文件，通过 `DCPCreatePlugin/DCPDestroyPlugin` 管理 `IPlugin` 生命周期。无 dlopen 插件时回退到 `AlgorithmRegistry`（向后兼容静态注册模式）。

```
PluginRuntimeDylib
  ├── m_mutex                ← 保护以下容器
  ├── m_plugins[]            ← LoadedPlugin 列表
  ├── m_algorithmIndex{}     ← algorithm → LoadedPlugin 映射
  ├── m_cachedAlgorithmList  ← 算法名缓存
  │
  └── LoadedPlugin（每个插件一个）
        ├── manifest         ← PluginManifest
        ├── dlHandle         ← dlopen 句柄
        └── plugin           ← std::unique_ptr<IPlugin, DestroyPluginFunc>
```

### PluginRuntimeManager（进程管理器，位于 `worker/`）

管理 Model A 独立子进程和 Model B PluginHost 进程：

```
PluginRuntimeManager
  ├── m_managerMutex          ← 保护全局索引
  ├── m_runtimes[]            ← RuntimeState 列表
  ├── m_algorithmIndex{}      ← algorithm → RuntimeState 映射
  ├── m_cachedAlgorithmList   ← 缓存的算法名列表
  │
  └── RuntimeState（每个插件一个）
        ├── manifest          ← PluginManifest
        ├── pid               ← 子进程 PID
        ├── client            ← brpc Channel + Stub
        ├── generation        ← 启动/重启计数
        ├── restarting        ← 重启中标志
        ├── stopping          ← 停止中标志
        ├── mutex             ← 单插件状态锁
        └── cv                ← 重启/停止等待条件变量
```

### PluginProcessLauncher（进程辅助，位于 `worker/`）

纯工具类，全部静态方法，无状态：

| 方法 | 功能 |
|------|------|
| `Launch()` | `posix_spawn` 拉起子进程 + 传递 `--manifest_path` + 管道等待 endpoint |
| `Terminate()` | SIGTERM → 轮询 waitpid → SIGKILL |
| `IsAlive()` | `waitpid(WNOHANG)` 检测存活，可回收僵尸进程 |

### PluginMainHelper（进程入口辅助）

将插件进程 `main()` 的样板封装为模板函数 `RunPluginMain<ServiceT>()`。

同时提供公共工具：
- `AllocateLoopbackPort()` — 分配空闲回环端口
- `IsDynamicEndpoint()` — 判断是否为 `localhost:0` 等动态端口标记

`RunPluginMain` 流程：
```
gflags::ParseCommandLineFlags
  → LoadPluginManifest(manifest_path)
  → ServiceT service(manifest)
  → server.AddService(&service)
  → 动态端口循环探测（AllocateLoopbackPort, 最多 32 次）
  → server.Start()
  → write(startup_notify_fd, "127.0.0.1:port\n")
  → server.RunUntilAskedToQuit()
```

### IPlugin / GenericDylibPlugin / PluginHostService

Model B 插件体系的三层结构：

```
IPlugin (接口)
  └── GenericDylibPlugin (通用 wrapper，通过 model_info.json 零代码适配)
        └── *.so (预编译算法库)
        
PluginRuntimeService (proto 生成的虚基类)
  └── PluginHostService (出进程宿主，桥接 brpc RPC → IPlugin)
```

- **`IPlugin`**：定义 `Execute()` 接口，Model B 插件通过 `DCPCreatePlugin/DCPDestroyPlugin` 工厂函数暴露
- **`GenericDylibPlugin`**：读取 `model_info.json`，将预编译 .so 的 C 函数包装为 `IPlugin` 接口
- **`PluginHostService`**：作为独立进程运行，dlopen .so 并桥接 brpc `PluginRuntimeService` RPC 到 `IPlugin::Execute()`

## 协议定义（plugin_runtime.proto）

```protobuf
service PluginRuntimeService {
  rpc Handshake(PluginHandshakeRequest) returns (PluginHandshakeResponse);
  rpc Execute(PluginExecuteRequest) returns (PluginExecuteResponse);
  rpc HealthCheck(PluginHealthCheckRequest) returns (PluginHealthCheckResponse);
}
```

### 请求/响应字段

**Handshake**：协议版本协商 + 插件身份校验
- Request: `protocol_version`
- Response: `code`, `message`, `protocol_version`, `plugin_id`, `plugin_version`, `algorithms[]`

**Execute**：算法执行
- Request: `request_id`, `algorithm`, `payload_json`, `timeout_ms`, `output_dir`
- Response: `code`, `message`, `result_type`, `result_data`, `result_path`, `result_filename`

**结果类型** (`PluginResultType`)：
| 值 | 含义 |
|----|------|
| `JSON` (1) | 结果内嵌为 JSON 字节 |
| `TEXT` (2) | 结果内嵌为纯文本 |
| `FILE_REF` (3) | 结果为文件引用（result_path + result_filename） |

## 错误码

所有错误码常量集中定义于 `PluginConstants.h`：

| 常量 | 码 | 来源 | 含义 |
|------|-----|------|------|
| `kPluginErrorOk` | 0 | 双方 | 成功 |
| `kPluginErrorProtocolMismatch` | 4001 | 插件 | Handshake 协议版本不匹配 |
| `kPluginErrorUnknownAlgorithm` | 4004 | 插件/Runtime | 未知算法 / 算法未注册 |
| `kPluginErrorMissingParam` | 4005 | 插件 | 缺少必要参数（如 output_dir） |
| `kPluginErrorBusinessError` | 2001 | 插件/Runtime | 算法执行业务错误 |
| `kPluginErrorTransportError` | 7001 | Manager | 传输层错误（brpc 失败 / 进程不可用） |

## 插件开发指南

### Model A（独立进程插件）

1. 创建插件目录：`plugins/<name>/`
2. 编写 `plugin.yaml`：声明 `plugin_id`、`entry`、`algorithms` 等
3. 实现 `PluginRuntimeService` 的 Handshake / Execute / HealthCheck（或使用 `PluginMainHelper` 简化）
4. 编写 Main 入口（使用 `PluginMainHelper`）：
   ```cpp
   #include "MyPluginService.h"
   #include "plugin/PluginMainHelper.h"
   int main(int argc, char* argv[]) {
       return dcp::RunPluginMain<dcp::MyPluginServiceImpl>(argc, argv);
   }
   ```
5. 配置 CMake：链接 `dcp_common`，输出到 `plugins/<name>/bin/`

### Model B（.so 动态库插件）

1. 准备预编译 .so 文件（包含算法入口函数，如 `SolveDemoModel`）
2. 编写 `model_info.json` 描述算法元数据
3. 通过 `GenericDylibPlugin` + `libdcp_generic_plugin.so` 零代码适配
4. 打包为 ZIP，放入 `plugin_zips/` 目录自动加载，或通过 HTTP API 手动加载

完整示例见 Bellhop（[plugins/bellhop/README.md](../../../plugins/bellhop/README.md)），开发者指南见 [docs/developer-guide.md](../../../docs/developer-guide.md)。

### plugin.yaml 完整字段

| 字段 | 类型 | 必填 | 说明 |
|------|------|------|------|
| `plugin_id` | string | ✓ | 全局唯一标识 |
| `plugin_version` | string | ✓ | 版本号 |
| `protocol_version` | int | ✓ | 协议版本（当前为 2） |
| `display_name` | string | ✓ | 展示用名称 |
| `entry` | string | | 可执行文件相对路径（Model A 使用） |
| `library` | string | | 动态库文件相对路径（Model B 使用，与 `entry` 二选一） |
| `algorithms` | string[] | ✓ | 提供的算法名列表，全局不可重复 |
| `default_timeout_ms` | int | | Execute 默认超时（毫秒），默认 30000 |
| `num_threads` | int | | 默认计算线程数，默认 1 |
| `max_result_size_mb` | int | | 结果大小上限（MB），0 表示不限制，默认 32 |
| `enabled` | bool | | 是否加载（可选，默认 true） |
| `calc_function_name` | string | | Model B 入口函数名（由 `PluginManifest` 从 `model_info.json` 自动填充） |

## 并发模型（PluginRuntimeManager）

### 双层锁设计

```
┌─────────────────────────────────────────────────┐
│  m_managerMutex（全局锁）                         │
│  保护：m_runtimes, m_algorithmIndex,             │
│        m_cachedAlgorithmList, m_stopping         │
├─────────────────────────────────────────────────┤
│  runtime->mutex（单插件锁）                        │
│  保护：pid, client, restarting, stopping,         │
│        generation                                 │
└─────────────────────────────────────────────────┘
```
