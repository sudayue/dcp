# DCP 插件架构说明

## 1. 运行模式

DCP 支持两种运行模式：

### 1.1 分布式模式（默认）

```
Master 进程 ──RPC──▶ Worker 进程 ──brpc──▶ Plugin 进程
```

特点：
- 完整的进程隔离
- 支持横向扩展
- 插件崩溃不影响 Worker/Master
- 适合生产环境

### 1.2 单机模式（Standalone）

```
Standalone 进程 ──进程内调用──▶ 算法库（AlgorithmRegistry）
```

特点：
- 单进程运行，无 RPC 开销
- 部署简单，依赖少
- 适合开发测试和轻量部署

启动方式：
```bash
# 单机模式
dcp_standalone --port=8710

# 分布式模式
dcp_master --port=8710 &
dcp_worker --master_endpoint=127.0.0.1:8710 &
```

API 完全兼容，两种模式使用相同的 HTTP 接口。

### 1.3 插件模型选型

DCP 支持两种插件接入模型，可根据场景选择：

| 维度 | Model A（独立进程） | Model B（.so 动态库） |
|------|------|------|
| **编译产物** | 独立可执行文件 | `.so` 动态库 |
| **基类** | 继承 `PluginServiceBase` | 实现 `IPlugin` 接口 |
| **入口** | `RunPluginMain<ServiceT>()` | `DCP_EXPORT_PLUGIN(PluginClass)` 宏 |
| **执行方式** | Worker 通过 `posix_spawn` 拉起子进程，brpc RPC 通信 | `PluginHost`（进程外 dlopen）或 `PluginRuntimeDylib`（进程内） |
| **进程隔离** | ✅ 完整隔离 | 可选（PluginHost 提供进程隔离） |
| **延迟** | 中等（RPC 开销） | 低—极低 |
| **推荐场景** | 生产环境 | 单机模式、低延迟场景、零代码适配 |

详见 [§2](#2-插件模型-bso-动态库插件)。

## 2. 插件模型 B：.so 动态库插件

Model B 是 DCP 新增的插件接入方式，插件编译为 `.so` 动态库，通过 `IPlugin` 统一接口与框架交互。
框架根据配置选择进程内加载（`PluginRuntimeDylib`）或进程外加载（`PluginHost`），兼顾性能和隔离性。

### 2.1 IPlugin 接口

所有 Model B 插件必须实现 `IPlugin` 接口（定义于 `src/common/plugin/IPlugin.h`）：

| 方法 | 说明 |
|------|------|
| `GetManifest()` | 返回插件元信息（`plugin_id`、`plugin_version`、`algorithms`） |
| `Initialize()` | 一次性初始化，在构造后、首次 `Execute` 前调用。返回非零表示初始化失败 |
| `Execute(ctx, result)` | 核心算法执行。**必须可重入**（多线程安全）。接收 `ExecutionContext`，填充 `ExecutionResult` |
| `IsHealthy()` | 健康检查，返回 `false` 时框架可能触发重启 |

C ABI 工厂函数（通过 `DCP_EXPORT_PLUGIN` 宏自动生成）：

```cpp
// 每个插件 .so 必须导出这两个符号
extern "C" dcp::IPlugin* DCPCreatePlugin(const dcp::PluginManifest* manifest);
extern "C" void DCPDestroyPlugin(dcp::IPlugin* plugin);
```

使用示例：

```cpp
// MyPlugin.h
#include "plugin/IPlugin.h"
class MyPlugin : public dcp::IPlugin {
public:
    explicit MyPlugin(const dcp::PluginManifest& manifest) : m_manifest(manifest) {}
    const dcp::PluginManifest& GetManifest() const override { return m_manifest; }
    int Initialize() override;
    int Execute(const dcp::ExecutionContext& ctx, dcp::ExecutionResult* result) override;
    bool IsHealthy() const override { return true; }
private:
    dcp::PluginManifest m_manifest;
};

// MyPlugin.cpp — 导出 C ABI 工厂
DCP_EXPORT_PLUGIN(MyPlugin)
```

### 2.2 PluginHost（进程隔离 .so 执行）

`PluginHost` 是一个通用宿主进程，接受 `--library=<path-to-.so>` 参数，
通过 `dlopen` 加载插件 .so，将 `IPlugin` 实例包装为 brpc `PluginRuntimeService`：

```
Worker (posix_spawn) → PluginHost (brpc server)
  PluginHost: dlopen(.so) → DCPCreatePlugin → IPlugin → PluginHostService
                                               ↓
                                    Handshake / Execute / HealthCheck
```

启动方式：
```bash
PluginHost --library=/path/to/libdcp_my_plugin.so --manifest_path=/path/to/plugin/dir \
           --listen_endpoint=localhost:0 --startup_notify_fd=<fd>
```

关键文件：
| 文件 | 职责 |
|------|------|
| `src/common/plugin/host/PluginHostMain.cpp` | 入口：dlopen + dlsym → 创建 IPlugin → 注册 brpc 服务 |
| `src/common/plugin/host/PluginHostService.h` | 桥接层：brpc RPC ↔ IPlugin 方法调用 |

与 Model A 的关键区别：
- Model A 插件自带 `main()` 函数，自行启动 brpc 服务
- Model B + PluginHost 的插件只需编译为 .so，由通用 `PluginHost` 统一启动
- 插件作者无需关心 brpc/gflags/进程通信，只需实现 `IPlugin` 接口

### 2.3 PluginRuntimeDylib（进程内 .so 执行）

`PluginRuntimeDylib` 实现 `PluginRuntime` 接口，通过 `dlopen/dlsym` 直接加载插件 .so，
无进程隔离和 RPC 开销。适用于单机模式（Standalone）和开发测试。

文件：`src/common/plugin/runtime/PluginRuntimeDylib.h`

架构：
```
Standalone 进程
  PluginRuntimeDylib
    ├─ dlopen(libdcp_<name>_plugin.so)
    ├─ dlsym(DCPCreatePlugin)
    ├─ IPlugin::Initialize()
    └─ IPlugin::Execute(ctx, result)  ← 直接函数调用，零 RPC 开销
```

支持完整的运行时插件管理（`LoadPlugin` / `UnloadPlugin` / `ListLoadedPlugins`）。

### 2.4 GenericDylibPlugin（零代码适配）

`GenericDylibPlugin` 实现 `IPlugin` 接口，通过读取 `model_info.json` 自动生成 `PluginManifest`，
无需编写任何 C++ 插件代码即可适配预编译算法 .so。

文件：`src/common/plugin/GenericDylibPlugin.h`

`model_info.json` 字段说明：

| 字段 | 说明 | 映射到 plugin.yaml |
|------|------|------|
| `name` | 算法名称 | → `plugin_id`（自动转换为 snake_case） |
| `version` | 版本号 | → `plugin_version`（自动去除 V/v 前缀） |
| `institution` | 机构名称 | → `display_name` |
| `calc_function_name` | 算法入口函数名（`extern "C"` 导出） | — |
| `dynamic_link_lib_name` | 算法 .so 文件名 | → `library` |
| `function` | 功能列表 | → `algorithms`（自动生成 `<plugin_id>-<suffix>` 格式） |

算法入口函数签名（所有插件统一）：
```cpp
extern "C" int CalcFunc(const std::string& input, std::string& output);
```

CMake 集成通过 `cmake/dcp_plugin_helpers.cmake` 中的 `dcp_configure_plugin()` 函数，
自动从 `model_info.json` 生成 `plugin.yaml`、`plugin_info.txt` 和构建目标：

```cmake
include(${PROJECT_SOURCE_DIR}/cmake/dcp_plugin_helpers.cmake)
# REAL 模式：使用预编译 .so；MOCK 模式：从源码编译
dcp_configure_plugin(ROOT "path/to/plugin" [MOCK])
```

参考示例：
- `plugins/demo_model/` — Mock 模式端到端验证
- `plugins/Ram_linux_lib_ZHC/` — 预编译 ARM64 .so 真实模式

### 2.5 运行模式汇总

| 模式 | 执行机制 | 进程隔离 | 延迟 | 适用场景 |
|------|----------|----------|------|----------|
| 分布式（Model A） | posix_spawn 插件可执行文件 + brpc RPC | ✅ 完整 | 中 | 生产环境 |
| 分布式（Model B + PluginHost） | posix_spawn PluginHost + dlopen .so + brpc RPC | ✅ 完整 | 中 | 混合负载 |
| 单机（Model B + PluginRuntimeDylib） | 进程内 dlopen .so，直接函数调用 | ❌ 无 | 极低 | 开发/单机部署 |
| 单机（AlgorithmRegistry） | 编译时静态注册，直接函数调用 | ❌ 无 | 极低 | 内置算法 |

## 3. 框架提供的通用能力

插件开发者无需重复编写样板代码，框架在 `dcp_common` 中提供：

| 组件 | 文件 | 用途 |
|------|------|------|
| `IPlugin` | `src/common/plugin/IPlugin.h` | **Model B** 插件统一接口：`GetManifest()` / `Initialize()` / `Execute()` / `IsHealthy()` |
| `DCP_EXPORT_PLUGIN` | `src/common/plugin/IPlugin.h` | **Model B** 宏：自动生成 C ABI 工厂函数 `DCPCreatePlugin` / `DCPDestroyPlugin` |
| `GenericDylibPlugin` | `src/common/plugin/GenericDylibPlugin.h` | **Model B** 零代码适配器：读取 `model_info.json` 自动生成 manifest |
| `PluginRuntimeDylib` | `src/common/plugin/runtime/PluginRuntimeDylib.h` | **Model B** 进程内 dlopen 运行时，支持动态加载/卸载 |
| `PluginHost` | `src/common/plugin/host/PluginHostMain.cpp` | **Model B** 通用宿主进程：dlopen .so → 注册 brpc 服务 |
| `PluginServiceBase` | `src/common/plugin/PluginServiceBase.h` | **Model A** 插件服务基类，内置 Handshake / HealthCheck，只需实现 Execute() |
| `PluginMainHelper` | `src/common/plugin/PluginMainHelper.h` | **Model A** `RunPluginMain<ServiceT>()` 一行调用完成进程启动全流程 |
| `PluginManifest` | `src/common/plugin/PluginManifest.h` | 解析 plugin.yaml（两种模型共用） |
| `PluginProcessLauncher` | `src/common/plugin/PluginProcessLauncher.h` | posix_spawn 拉起插件子进程 |
| `PluginRuntimeManager` | `src/common/plugin/PluginRuntimeManager.h` | Worker 侧管理插件进程生命周期 |
| `PluginConstants.h` | `src/common/plugin/PluginConstants.h` | 统一错误码与协议版本号常量 |
| `AlgorithmRegistry` | `src/common/algorithm/AlgorithmRegistry.h` | 单机模式静态算法注册表 |

## 4. 插件包结构

### Model A 独立进程插件

```text
plugins/<name>/
├── plugin.yaml          # 插件清单
├── CMakeLists.txt       # 构建配置
└── src/
    ├── <Name>PluginService.h   # 继承 PluginServiceBase，声明 Execute()
    ├── <Name>PluginService.cpp # Execute() 实现
    ├── <Name>PluginMain.cpp    # main() 入口，调用 RunPluginMain
    ├── <Name>Algorithm.cpp     # 单机模式静态注册（可选）
    └── <Name>Compute.cpp       # 共享计算模块（推荐）
```

构建产物输出到 `build/<mode>/plugins/<name>/bin/dcp_plugin_<name>`。

### Model B .so 动态库插件

```text
plugins/<name>/
├── plugin.yaml              # 插件清单（使用 library 字段）
├── model_info.json          # 自描述元信息（GenericDylibPlugin 需要）
├── include/
│   └── <algo>.h             # 算法头文件
├── lib/
│   └── <algo>.so            # 预编译算法库
└── src/
    └── <algo>_algo.cpp      # Mock 模式算法源码
```

构建产物：`build/<mode>/plugins/<name>/lib/libdcp_<name>_plugin.so`。

### plugin.yaml 参考

```yaml
plugin_id: <name>
plugin_version: "1.0.0"
protocol_version: 2                     # 须与 PluginConstants.h::kPluginProtocolVersion 一致
display_name: <Name> Plugin
entry: bin/dcp_plugin_<name>           # Model A：独立可执行文件
# library: lib/libdcp_<name>_plugin.so   # Model B：动态库（二选一）
algorithms:
  - <algo-name>
default_timeout_ms: 120000
num_threads: 4                          # 默认计算线程数
max_result_size_mb: 0                   # 结果大小上限，0 不限制
enabled: true
```

## 5. 插件协议

定义文件：`src/common/proto/plugin_runtime.proto`（`package dcp.plugin.v1`）

> **协议版本号**：当前为 **2**，定义在 `PluginConstants.h::kPluginProtocolVersion`。`plugin.yaml`
> 中的 `protocol_version` 字段必须与此值一致，否则 Handshake 将返回 `kPluginErrorProtocolMismatch`。

服务与请求/响应字段：

| RPC | Request | Response |
|-----|---------|----------|
| `Handshake` | `protocol_version` | `code`, `message`, `protocol_version`, `plugin_id`, `plugin_version`, `algorithms` |
| `Execute` | `request_id`, `algorithm`, `payload_json`, `timeout_ms`, `output_dir` | `code`, `message`, `result`（AlgorithmResult） |
| `HealthCheck` | — | `code`, `message` |

`AlgorithmResult` 支持三种结果类型：
- `RESULT_TYPE_JSON` — JSON 结果在 `result_data` 中
- `RESULT_TYPE_TEXT` — 文本结果在 `result_data` 中
- `RESULT_TYPE_FILE_REF` — 文件引用，`result_path` + `result_filename` 指向输出文件

## 6. Bellhop 参考实现

bellhop 是当前最简插件实现范本，目录结构：

```
plugins/bellhop/
├── plugin.yaml                    # 清单：plugin_id、algorithms、entry 等
├── CMakeLists.txt                 # 构建：链接 dcp_common + bellhop_core
└── src/
    ├── BellhopCompute.h/cpp       # 共享计算核心（分布式 + 单机共用）
    ├── BellhopPluginService.h/cpp # 继承 PluginServiceBase，仅实现 Execute()
    ├── BellhopPluginMain.cpp      # main() 调用 RunPluginMain<>()（8 行）
    └── BellhopAlgorithm.cpp       # 单机模式 AlgorithmRegistry 静态注册
```

关键模式：

```cpp
// BellhopPluginMain.cpp — 一行完成所有进程启动逻辑
int main(int argc, char* argv[]) {
    return dcp::RunPluginMain<dcp::BellhopPluginServiceImpl>(argc, argv);
}

// BellhopPluginService.cpp — 只需实现 Execute()
void BellhopPluginServiceImpl::Execute(...) {
    brpc::ClosureGuard guard(done);
    // 1. 校验 algorithm + 必填参数
    // 2. 调用 RunBellhopCompute(payload_json, output_dir, &path, &name)
    // 3. 构造 AlgorithmResult（FILE_REF / JSON / TEXT）
    // 4. 设置 response->code / message
}
```

See [plugins/bellhop/README.md](../plugins/bellhop/README.md) for details.

## 7. Worker 侧接入

Worker 使用 `PluginRuntimeManager` 管理插件：

1. `LoadFromDirectory(pluginRootDir)` — 扫描目录、解析 manifest
2. 通过 `PluginProcessLauncher::Launch` 拉起插件子进程
3. 子进程通过 `startup_notify_fd` 上报实际监听地址
4. 建立 brpc Channel，调用 `Handshake` 校验协议版本与算法列表
5. 注册算法到 `algorithm → runtime` 映射表
6. 收到 Master 的 `ExecuteJob` 后，调用 `PluginRuntime::Execute`

## 8. （附）历史：旧 .so 模型与新 .so 模型的区别

旧模型（`PluginLoader` + `DcpPluginApi` + `.so`）的问题：
- 插件崩溃会直接影响 Worker（无进程隔离）
- `dlopen/dlsym` 仅支持 C ABI 函数指针，缺乏生命周期管理
- 多语言支持差
- 生命周期和治理能力弱

新模型（`IPlugin` + `PluginHost` / `PluginRuntimeDylib`）的改进：
- `PluginHost` 提供独立进程运行 .so（进程隔离），通过 brpc RPC 通信
- `PluginRuntimeDylib` 提供进程内执行（零延迟），适合单机模式
- `IPlugin` 接口提供完整的生命周期管理（`Initialize` → `Execute` → `Shutdown`）
- `DCP_EXPORT_PLUGIN` 宏统一管理 C ABI 工厂函数
- `GenericDylibPlugin` 实现零代码适配，无需编写插件 C++ 代码

详见 [§2](#2-插件模型-bso-动态库插件)。

## 9. 单机模式架构

单机模式通过 `JobExecutor` 抽象接口复用 `MasterServiceImpl`：

```
┌──────────────────────────────────────────────────────────┐
│                   MasterServiceImpl                       │
│                          │                                │
│                    JobExecutor (抽象)                      │
│                          │                                │
│         ┌────────────────┼────────────────┐              │
│         ▼                ▼                ▼              │
│  RpcJobExecutor   LocalJobExecutor   (其他实现)           │
│  (分布式)          (单机)                                  │
│         │                │                                │
│         ▼                ▼                                │
│  brpc Channel     PluginRuntimeInProcess                 │
│         │                │                                │
│         ▼                ▼                                │
│     Worker         AlgorithmRegistry                      │
└──────────────────────────────────────────────────────────┘
```

### 9.1 核心组件

| 组件 | 位置 | 说明 |
|------|------|------|
| `JobExecutor` | `src/common/executor/` | 作业执行器抽象接口 |
| `LocalJobExecutor` | `src/common/executor/` | 本地执行器，调用 `PluginRuntimeInProcess` |
| `PluginRuntimeInProcess` | `src/common/plugin/` | 进程内查找 `AlgorithmRegistry` 执行算法 |
| `AlgorithmRegistry` | `src/common/algorithm/` | 编译时静态算法注册表 |
| `MasterServiceImpl` | `src/master/service/` | 统一业务逻辑（两种模式共用） |

### 9.2 新增算法（单机模式注册）

```cpp
// plugins/<name>/src/<Name>Algorithm.cpp
#include "algorithm/AlgorithmRegistry.h"
#include "BellhopCompute.h"  // 或自定义计算模块

namespace dcp {
namespace {

int ExecuteMyAlgo(const google::protobuf::Message* request,
                  google::protobuf::Message* response) {
    // 从 PluginExecuteRequest 取参数，调用计算函数，填充 PluginExecuteResponse
    return 0;
}

AlgorithmInfo MakeMyAlgoInfo() {
    AlgorithmInfo info;
    info.name = "my-algo";
    info.version = "1.0.0";
    info.execute = ExecuteMyAlgo;
    return info;
}

static AlgorithmRegistrar g_registrar("my-algo", MakeMyAlgoInfo());

}  // namespace
}  // namespace dcp
```

然后在 `src/algorithm/CMakeLists.txt` 的 `DCP_ALGORITHM_REGISTRATION_SOURCES` 中添加注册源文件。

## 10. 相关文档

- [architecture.md](architecture.md) — 总体架构与目录约定
- [developer-guide.md](developer-guide.md) — 开发者流程（含新增插件完整步骤）
- [source-modules.md](source-modules.md) — 源码模块索引与调用链
