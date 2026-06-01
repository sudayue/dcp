# plugin — 插件运行时管理

插件子系统负责在 Worker 进程中管理外部算法插件的生命周期：发现、加载、通信、容错与终止。
同时提供进程内模式（`PluginRuntimeInProcess`）供单机部署使用。

## 架构总览

```
                        ┌───────────────────────────────────────────────┐
                        │              Worker 进程                       │
                        │                                               │
  plugin.yaml ──▶ PluginManifest ──▶ PluginRuntimeManager               │
                        │                  │                             │
                        │    ┌─────────────┼──────────────┐              │
                        │    ▼             ▼              ▼              │
                        │  RuntimeState  RuntimeState  RuntimeState      │
                        │  (bellhop)     (future)     (future)          │
                        │    │                                             │
                        │    │ brpc Channel                               │
                        │    ▼                                             │
                        │  ┌─────────────────┐                           │
                        │  │ 插件子进程        │                           │
                        │  │ PluginRuntime    │                           │
                        │  │ Service impl     │                           │
                        │  └─────────────────┘                           │
                        │                                               │
                        │  PluginRuntimeInProcess ──▶ AlgorithmRegistry  │
                        │  (进程内模式，无子进程)                          │
                        └───────────────────────────────────────────────┘
```

## 文件清单

| 文件 | 行数 | 职责 |
|------|------|------|
| `PluginManifest.h` | 68 | 插件清单数据结构 + 发现/加载接口 + `NormalizeAlgorithms` 声明 |
| `PluginManifest.cpp` | 154 | `plugin.yaml` 解析、校验、目录发现、algorithms 预规范化 |
| `PluginConstants.h` | 48 | 插件子系统共享常量（协议版本 + 错误码） |
| `PluginRuntime.h` | 60 | 插件运行时**抽象接口**（策略模式） |
| `PluginRuntimeInProcess.h` | 89 | 进程内运行时声明 |
| `PluginRuntimeInProcess.cpp` | 73 | 进程内运行时实现，直接调用 `AlgorithmRegistry` |
| `PluginRuntimeManager.h` | 94 | 独立进程运行时声明（子进程 + brpc + 算法列表缓存） |
| `PluginRuntimeManager.cpp` | 368 | 进程管理、Handshake、Execute、自动重启 |
| `PluginProcessLauncher.h` | 62 | 进程拉起/终止/存活检测接口 |
| `PluginProcessLauncher.cpp` | 192 | `posix_spawn` + `ReadFirstLine` 管道协议 + 优雅终止 |
| `PluginServiceBase.h` | 45 | **NEW** 插件服务基类：内置 Handshake/HealthCheck，子类仅实现 Execute() |
| `PluginServiceBase.cpp` | 40 | Handshake 校验协议版本、返回 manifest 元信息；HealthCheck 返回 ok |
| `PluginMainHelper.h` | 100 | **NEW** `RunPluginMain<ServiceT>()` 模板 + `AllocateLoopbackPort` 等工具 |
| `PluginMainHelper.cpp` | 50 | gflags DEFINE + `AllocateLoopbackPort`/`IsDynamicEndpoint` 实现 |

## 核心类与关系

### PluginRuntime（抽象接口）

```cpp
class PluginRuntime {
public:
    virtual bool LoadFromDirectory(const std::string& pluginRootDir) = 0;
    virtual void StopAll() = 0;
    virtual bool HasAlgorithm(const std::string& algorithm) const = 0;
    virtual std::vector<std::string> ListAlgorithms() const = 0;
    virtual bool Execute(const std::string& algorithm,
                         const std::string& requestId,
                         const std::string& payloadJson,
                         const std::string& outputDir,
                         PluginExecutionResult* result) = 0;
};
```

两个实现：

| 实现 | 场景 | 通信方式 | 进程隔离 |
|------|------|----------|----------|
| `PluginRuntimeManager` | 分布式/生产部署 | brpc RPC | ✅ 独立子进程 |
| `PluginRuntimeInProcess` | 单机/开发测试 | 函数调用 | ❌ 同进程 |

调用方（Worker/Standalone）通过 `PluginRuntime*` 指针操作，运行时切换实现。

### PluginManifest（清单模型）

`PluginManifest` 结构体与 `plugin.yaml` 字段一一对应：

```yaml
plugin_id: bellhop          # → manifest.pluginId
plugin_version: "2.0.0"     # → manifest.pluginVersion
protocol_version: 2         # → manifest.protocolVersion
display_name: Bellhop Plugin # → manifest.displayName
entry: bin/dcp_plugin_bellhop  # → manifest.entry → manifest.entryPath（绝对路径）
algorithms:                  # → manifest.algorithms
  - bellhop-tl
default_timeout_ms: 120000  # → manifest.defaultTimeoutMs
enabled: true               # → manifest.enabled
```

**运行时填充字段**（非 YAML 来源）：
- `packageDir`：规范化后的插件包根目录绝对路径
- `entryPath`：entry 解析后的绝对路径，供 `posix_spawn` 使用
- `algorithms`：加载后自动执行 `NormalizeAlgorithms`（去空、排序、去重），保证 Handshake 对比时无需重复排序

### PluginRuntimeManager（进程管理器）

内部数据结构：

```
PluginRuntimeManager
  ├── m_managerMutex          ← 保护全局索引
  ├── m_runtimes[]            ← RuntimeState 列表
  ├── m_algorithmIndex{}      ← algorithm → RuntimeState 映射
  ├── m_cachedAlgorithmList   ← 缓存的算法名列表（LoadFromDirectory/StopAll 时更新）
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

### PluginProcessLauncher（进程辅助）

纯工具类，全部静态方法，无状态：

| 方法 | 功能 |
|------|------|
| `Launch()` | `posix_spawn` 拉起子进程 + 传递 `--manifest_path` + 管道等待 endpoint |
| `Terminate()` | SIGTERM → 轮询 waitpid → SIGKILL |
| `IsAlive()` | `waitpid(WNOHANG)` 检测存活，可回收僵尸进程 |

### PluginServiceBase（服务基类） — NEW

重构后新增。为插件服务提供 **Handshake / HealthCheck 的通用实现**，子类仅需重写 `Execute()`。

```
PluginRuntimeService（proto 生成的虚基类）
  └── PluginServiceBase          ← 内置 Handshake + HealthCheck
        └── BellhopPluginServiceImpl  ← 仅实现 Execute()
```

- 构造函数接受 `const PluginManifest&`，内部保存副本
- `Handshake()`：校验 `protocol_version`，返回 manifest 中的 `plugin_id` / `plugin_version` / `algorithms`
- `HealthCheck()`：直接返回 `kPluginErrorOk`
- 错误码统一使用 `PluginConstants.h` 常量
- `GetManifest()` 可由子类调用获取 manifest 信息

### PluginMainHelper（进程入口辅助） — NEW

重构后新增。将插件进程 `main()` 的 ~140 行样板封装为模板函数 `RunPluginMain<ServiceT>()`。

同时提供公共工具：
- `AllocateLoopbackPort()` — 分配空闲回环端口（原在 BellhopPluginMain 和 3 个测试文件中各一份）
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

## 详细流程

### 1. 插件发现与加载

```
LoadFromDirectory(pluginRootDir)
  │
  ├─ StopAll()                          ← 先清理已有运行时
  │
  ├─ DiscoverPluginManifests(rootDir)   ← 扫描目录
  │    │
  │    ├─ 布局1: rootDir/plugin.yaml    ← 根目录即包
  │    └─ 布局2: rootDir/*/plugin.yaml  ← 子目录即包
  │    │
  │    ├─ LoadPluginManifest()          ← 逐包解析
  │    │    ├─ ParseManifest()          ← YAML 字段校验
  │    │    ├─ NormalizeAlgorithms()    ← 预规范化 algorithms（去空、排序、去重）
  │    │    ├─ 解析 entryPath 绝对路径
  │    │    └─ 校验 entry 文件存在
  │    │
  │    └─ 过滤 enabled=false 的包
  │
  ├─ 逐插件 StartRuntimeLocked()
  │    ├─ PluginProcessLauncher::Launch()  ← 拉起子进程（含 --manifest_path）
  │    ├─ BuildClient()                    ← 创建 brpc Channel + Stub
  │    └─ Handshake()                      ← 握手校验
  │
  ├─ 算法去重检查                           ← 全局唯一
  │    └─ 冲突则 StopRuntimeLocked() 并跳过
  │
  └─ 写入 m_runtimes + m_algorithmIndex + m_cachedAlgorithmList
```

### 2. 插件进程启动（Launch 协议）

```
父进程 (Worker)                          子进程 (Plugin)
     │                                       │
     ├─ pipe(pipefd)                         │
     ├─ posix_spawn(entry,                   │
     │    --listen_endpoint=localhost:0,     │
     │    --startup_notify_fd=writeFd,       │
     │    --manifest_path=packageDir) ──▶     │
     │                                       ├─ gflags 解析参数
     │                                       ├─ 从 plugin.yaml 读取 manifest
     │                                       ├─ AllocateLoopbackPort()
     │                                       ├─ brpc::Server.Start()
     │                                       ├─ write(writeFd, "127.0.0.1:port\n")
     │  ◀── poll(readFd) ──────────────────┤
     ├─ ReadFirstLine() → endpoint          │
     │                                       ├─ close(writeFd)
     ├─ close(readFd)                       │
     │                                       └─ RunUntilAskedToQuit()
     └─ 返回 {pid, endpoint}
```

关键约束：
- `--listen_endpoint=localhost:0` 表示让插件自行分配端口
- `--startup_notify_fd=<fd>` 为管道写端，插件就绪后写入实际监听地址
- `--manifest_path=<packageDir>` 传递插件包根目录，插件进程自行读取 `plugin.yaml` 获取 Handshake 数据
- 父进程通过 `poll()` 带超时等待，`ReadFirstLine()` 严格只读首行（遇换行即停止）
- 超时则 `Terminate` 子进程

### 3. Handshake 握手

```
Handshake(runtime, client)
  │
  ├─ 循环轮询（直到超时 kPluginHandshakeTimeoutMs=3000ms）
  │    ├─ RPC: Handshake(protocol_version=2)
  │    │
  │    ├─ 成功时校验：
  │    │    ├─ protocol_version == manifest.protocolVersion
  │    │    ├─ plugin_id == manifest.pluginId
  │    │    ├─ plugin_version == manifest.pluginVersion
  │    │    └─ algorithms 集合 == manifest.algorithms（排序后比较）
  │    │
  │    └─ 失败/未就绪 → sleep(100ms) → 重试
  │
  └─ 超时 → 返回 false
```

三方一致性保证（整改后变为**双方自动对齐**）：
1. **plugin.yaml**：唯一事实来源（Single Source of Truth）
2. **HandshakeResponse**：插件进程从 `--manifest_path` 指向的 `plugin.yaml` 自读取，不再硬编码
3. **PluginRuntimeManager**：校验 yaml 声明值与 Handshake 返回值一致，不一致则拒绝加载

Worker 侧从 `plugin.yaml` 解析 manifest；插件进程也从同一个 `plugin.yaml` 读取 Handshake 数据。
两者读取同一文件，消除了三处分别硬编码导致的不一致风险。

### 4. Execute 执行

```
Execute(algorithm, requestId, payloadJson, outputDir, result)
  │
  ├─ m_algorithmIndex 查找 runtime
  ├─ EnsureRuntimeHealthy(runtime)
  │    ├─ 检查 restarting → 等待 cv
  │    ├─ 检查 stopping → 返回 false
  │    ├─ 检查 client 有效性 + IsAlive(pid) → 健康
  │    └─ 不健康 → RestartRuntime()
  │
  ├─ 首次 Invoke (brpc Execute RPC)
  │    ├─ 成功 → 返回
  │    └─ 失败 ↓
  │
  ├─ RestartRuntime()  ← 自动重启
  │    ├─ 等待 restarting 标志清除
  │    ├─ 设置 restarting = true
  │    ├─ StopRuntimeLocked()
  │    ├─ sleep(100ms)
  │    ├─ StartRuntimeLocked() ← 重新 Launch + Handshake
  │    ├─ restarting = false
  │    └─ cv.notify_all()
  │
  └─ 二次 Invoke (使用新 client 重试)
       ├─ 成功 → 返回
       └─ 失败 → 返回传输错误
```

### 5. 进程终止

```
Terminate(pid)
  │
  ├─ kill(pid, SIGTERM)
  ├─ 循环 20 次（每次 50ms）：
  │    └─ waitpid(WNOHANG) → 已退出则返回
  │
  └─ kill(pid, SIGKILL)   ← 优雅终止超时，强制杀死
     └─ waitpid(0)         ← 阻塞回收
```

### 6. 进程内模式执行

```
PluginRuntimeInProcess::Execute(algorithm, ..., result)
  │
  ├─ AlgorithmRegistry::GetAlgorithm(algorithm)
  │    └─ 找不到 → result.code = kPluginErrorUnknownAlgorithm, return false
  │
  ├─ info->execute(payloadJson, outputDir, &outputPath, &outputFilename)
  │    └─ 返回非零 → result.code = kPluginErrorBusinessError, return false
  │
  └─ 填充 result:
       ├─ code = 0
       ├─ resultType = PLUGIN_RESULT_TYPE_FILE_REF
       ├─ resultPath = outputPath
       └─ resultFilename = outputFilename
```

## 并发模型

### 双层锁设计

```
┌─────────────────────────────────────────────────┐
│  m_managerMutex（全局锁）                         │
│  保护：m_runtimes, m_algorithmIndex,             │
│        m_cachedAlgorithmList, m_stopping         │
│  操作：HasAlgorithm, ListAlgorithms,              │
│        LoadFromDirectory, StopAll, Execute入口    │
├─────────────────────────────────────────────────┤
│  runtime->mutex（单插件锁）                        │
│  保护：pid, client, restarting, stopping,         │
│        generation                                 │
│  操作：StartRuntimeLocked, StopRuntimeLocked,     │
│        EnsureRuntimeHealthy, RestartRuntime       │
└─────────────────────────────────────────────────┘
```

### 竞态保护场景

| 场景 | 保护机制 |
|------|----------|
| Execute 期间插件崩溃 | `EnsureRuntimeHealthy` 检测 + `RestartRuntime` |
| 多线程同时 Execute 同一插件 | `runtime->mutex` 保护 client 替换 |
| 重启期间新 Execute 到来 | `restarting` 标志 + `cv.wait()` |
| StopAll 期间正在重启 | `stopping` 标志阻止重启，`cv.wait()` 等待重启完成 |
| LoadFromDirectory 与并发 Execute | `LoadFromDirectory` 先 `StopAll`，再整体替换 `m_runtimes` |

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

所有错误码常量集中定义于 `PluginConstants.h`，Worker 侧与插件侧统一使用：

| 常量 | 码 | 来源 | 含义 |
|------|-----|------|------|
| `kPluginErrorOk` | 0 | 双方 | 成功 |
| `kPluginErrorProtocolMismatch` | 4001 | 插件 | Handshake 协议版本不匹配 |
| `kPluginErrorUnknownAlgorithm` | 4004 | 插件/InProcess/Manager | 未知算法 / 算法未注册 |
| `kPluginErrorMissingParam` | 4005 | 插件 | 缺少必要参数（如 output_dir） |
| `kPluginErrorBusinessError` | 2001 | 插件/InProcess | 算法执行业务错误 |
| `kPluginErrorTransportError` | 7001 | Manager | 传输层错误（brpc 失败 / 进程不可用） |

## 配置常量

协议版本与错误码定义于 `PluginConstants.h`，超时常量定义于 `PluginRuntimeManager.cpp` 局部：

| 常量 | 值 | 定义位置 | 用途 |
|------|-----|----------|------|
| `kPluginProtocolVersion` | 2 | `PluginConstants.h` | Worker 与插件的协议版本，变更需双方同步 |
| `kPluginHandshakeTimeoutMs` | 3000 | `PluginRuntimeManager.cpp` | Handshake 轮询超时 |
| `kPluginConnectTimeoutMs` | 500 | `PluginRuntimeManager.cpp` | brpc Channel 连接超时 |
| `kPluginRpcTimeoutMs` | 1000 | `PluginRuntimeManager.cpp` | brpc RPC 默认超时 |
| `kPluginRestartWaitMs` | 100 | `PluginRuntimeManager.cpp` | 重启前等待间隔 |
| `defaultTimeoutMs` | 30000（默认）/ 120000（bellhop） | `plugin.yaml` | Execute 请求超时 |

## 插件开发指南

### 新增插件的简化步骤（使用框架基类）

1. **创建插件目录**：`plugins/<name>/`
2. **编写 `plugin.yaml`**：声明 `plugin_id`、`entry`、`algorithms` 等
3. **继承 `PluginServiceBase` 实现 Execute()**：
   - Handshake / HealthCheck 由基类提供，无需手写
   - Execute() 中校验参数 → 执行算法 → 构造 AlgorithmResult
4. **编写 Main 入口**（5 行）：
   ```cpp
   #include "MyPluginService.h"
   #include "plugin/PluginMainHelper.h"
   int main(int argc, char* argv[]) {
       return dcp::RunPluginMain<dcp::MyPluginServiceImpl>(argc, argv);
   }
   ```
   `RunPluginMain` 自动完成 gflags 解析、manifest 加载、brpc 注册、动态端口、通知父进程。
5. **配置 CMake**：链接 `dcp_common`，输出到 `plugins/<name>/bin/`

完整示例见 Bellhop：[plugins/bellhop/README.md](../../../plugins/bellhop/README.md)，
开发者指南见 [docs/developer-guide.md](../../../docs/developer-guide.md) §3。

### plugin.yaml 完整字段

| 字段 | 类型 | 必填 | 说明 |
|------|------|------|------|
| `plugin_id` | string | ✓ | 全局唯一标识，须与 Handshake 返回一致 |
| `plugin_version` | string | ✓ | 版本号，须与 Handshake 返回一致 |
| `protocol_version` | int | ✓ | 协议版本（当前为 2），须与 Worker 侧 `kPluginProtocolVersion` 一致 |
| `display_name` | string | ✓ | 展示用名称 |
| `entry` | string | | 可执行文件相对路径（Model A 使用） |
| `library` | string | | 动态库文件相对路径（Model B 使用，与 `entry` 二选一） |
| `algorithms` | string[] | ✓ | 提供的算法名列表，全局不可重复 |
| `default_timeout_ms` | int | | Execute 默认超时（毫秒），默认 30000 |
| `num_threads` | int | | 默认计算线程数，入参未指定时使用，默认 1 |
| `max_result_size_mb` | int | | 结果大小上限（MB），超过则拒绝返回，0 表示不限制，默认 32 |
| `enabled` | bool | | 是否加载（可选，默认 true） |

## 依赖关系

```
PluginConstants          → （无外部依赖，纯常量头文件）
PluginManifest           → yaml-cpp, std::filesystem, <algorithm>
PluginProcessLauncher    → POSIX (posix_spawn, pipe, poll, waitpid, signal)
PluginRuntimeManager     → brpc (Channel, Controller, Stub), PluginConstants, PluginProcessLauncher, PluginManifest
PluginRuntimeInProcess   → PluginConstants, AlgorithmRegistry
PluginRuntime (接口)     → plugin_runtime.pb.h (PluginResultType)
```

CMake 目标：编译为 `dcp_common` 静态库的一部分，依赖 `dcp::brpc`、`dcp::yaml_cpp`、`protobuf::libprotobuf`。

## 整改记录

以下记录了已完成的代码整改项，每项对应一个已识别的问题：

### 整改1: 统一错误码常量（消除 PluginExecutionResult 映射不一致）

**问题**：`PluginRuntimeInProcess` 用 `4004` 表示未知算法，`PluginRuntimeManager` 用 `404`；执行失败码散落为魔数。

**方案**：新建 `PluginConstants.h`，集中定义所有错误码常量（`kPluginErrorOk`、`kPluginErrorUnknownAlgorithm`、`kPluginErrorBusinessError`、`kPluginErrorTransportError` 等），`PluginRuntimeManager.cpp` 与 `PluginRuntimeInProcess.cpp` 统一引用，消除魔数。原来 Manager 的 `404` 统一为 `kPluginErrorUnknownAlgorithm = 4004`，与插件侧 proto 响应一致。

**涉及文件**：`PluginConstants.h`（新建）、`PluginRuntimeManager.cpp`、`PluginRuntimeInProcess.cpp`

### 整改2: 插件端从 plugin.yaml 自读取（消除 Handshake 硬编码散落三处）

**问题**：`plugin_id`、`plugin_version`、`algorithms` 在 `plugin.yaml`、`BellhopPluginService.cpp`、`PluginRuntimeManager.cpp` 三处独立维护，变更时需手动同步三方。

**方案**：`Launch()` 新增 `--manifest_path=<packageDir>` 参数传递给插件子进程；插件进程启动时自行读取 `plugin.yaml`，Handshake 返回值来源于 yaml 解析结果而非硬编码。plugin.yaml 成为唯一事实来源（Single Source of Truth），Worker 侧与插件侧读取同一文件，消除不一致风险。

**涉及文件**：`PluginProcessLauncher.h`、`PluginProcessLauncher.cpp`、`PluginRuntimeManager.cpp`、`BellhopPluginService.h`、`BellhopPluginService.cpp`、`BellhopPluginMain.cpp`、`plugins/bellhop/CMakeLists.txt`

### 整改3: 预规范化 algorithms（消除 NormalizeAlgorithms 重复排序）

**问题**：`ValidateHandshakeAlgorithms` 每次调用都对 manifest 和 handshake 的 algorithms 做排序+去重，但 manifest 侧的算法列表在加载后不变。

**方案**：将 `NormalizeAlgorithms` 函数从 `PluginRuntimeManager.cpp` 局部移到 `PluginManifest.h/cpp` 作为公开工具函数；`LoadPluginManifest` 解析成功后自动对 `algorithms` 执行一次规范化。`ValidateHandshakeAlgorithms` 中 manifest 侧直接使用已预规范化的 `runtime->manifest.algorithms`，仅对 handshake response 侧做规范化。

**涉及文件**：`PluginManifest.h`、`PluginManifest.cpp`、`PluginRuntimeManager.cpp`

### 整改4: ReadPipeLine 改为 ReadFirstLine（严格只读第一行）

**问题**：`ReadPipeLine` 会读完整个管道内容再 trim，子进程意外写入多行时会包含多余数据。管道协议约定子进程仅写入一行 endpoint。

**方案**：将 `ReadPipeLine(int fd)` 替换为 `ReadFirstLine(int fd)`，逐字节读取，遇到 `\n` 即停止，忽略后续数据。更严格匹配管道协议，防止意外多行输出干扰解析。

**涉及文件**：`PluginProcessLauncher.cpp`

### 整改5: 缓存算法列表（消除 ListAlgorithms 拷贝开销）

**问题**：`ListAlgorithms()` 每次调用都 lock + 遍历整个 `m_algorithmIndex` map 拷贝到 vector，频繁调用有开销。

**方案**：`PluginRuntimeManager` 新增 `m_cachedAlgorithmList` 成员，在 `LoadFromDirectory` 写入 `m_algorithmIndex` 后同步构建，在 `StopAll` 时清空。`ListAlgorithms()` 直接返回缓存副本。

**涉及文件**：`PluginRuntimeManager.h`、`PluginRuntimeManager.cpp`
