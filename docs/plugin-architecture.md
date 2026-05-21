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

## 2. 框架提供的通用能力

插件开发者无需重复编写样板代码，框架在 `dcp_common` 中提供：

| 组件 | 文件 | 用途 |
|------|------|------|
| `PluginServiceBase` | `src/common/plugin/PluginServiceBase.h` | 插件服务基类，内置 Handshake / HealthCheck，只需实现 Execute() |
| `PluginMainHelper` | `src/common/plugin/PluginMainHelper.h` | `RunPluginMain<ServiceT>()` 一行调用完成进程启动全流程 |
| `PluginManifest` | `src/common/plugin/PluginManifest.h` | 解析 plugin.yaml |
| `PluginProcessLauncher` | `src/common/plugin/PluginProcessLauncher.h` | posix_spawn 拉起插件子进程 |
| `PluginRuntimeManager` | `src/common/plugin/PluginRuntimeManager.h` | Worker 侧管理插件进程生命周期 |
| `PluginConstants.h` | `src/common/plugin/PluginConstants.h` | 统一错误码与协议版本号常量 |
| `AlgorithmRegistry` | `src/common/algorithm/AlgorithmRegistry.h` | 单机模式静态算法注册表 |

## 3. 插件包结构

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

## 4. 插件协议

定义文件：`src/common/proto/plugin_runtime.proto`（`package dcp.plugin.v1`）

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

## 5. Bellhop 参考实现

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

## 6. Worker 侧接入

Worker 使用 `PluginRuntimeManager` 管理插件：

1. `LoadFromDirectory(pluginRootDir)` — 扫描目录、解析 manifest
2. 通过 `PluginProcessLauncher::Launch` 拉起插件子进程
3. 子进程通过 `startup_notify_fd` 上报实际监听地址
4. 建立 brpc Channel，调用 `Handshake` 校验协议版本与算法列表
5. 注册算法到 `algorithm → runtime` 映射表
6. 收到 Master 的 `ExecuteJob` 后，调用 `PluginRuntime::Execute`

## 7. 为什么废弃旧 `.so` 模型

旧模型的问题：
- 插件崩溃会直接影响 Worker
- `dlopen/dlsym` 可维护性差
- 多语言支持差
- 生命周期和治理能力弱

当前 brpc 插件进程模型更适合长期演进。

## 8. 单机模式架构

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

### 8.1 核心组件

| 组件 | 位置 | 说明 |
|------|------|------|
| `JobExecutor` | `src/common/executor/` | 作业执行器抽象接口 |
| `LocalJobExecutor` | `src/common/executor/` | 本地执行器，调用 `PluginRuntimeInProcess` |
| `PluginRuntimeInProcess` | `src/common/plugin/` | 进程内查找 `AlgorithmRegistry` 执行算法 |
| `AlgorithmRegistry` | `src/common/algorithm/` | 编译时静态算法注册表 |
| `MasterServiceImpl` | `src/master/service/` | 统一业务逻辑（两种模式共用） |

### 8.2 新增算法（单机模式注册）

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

## 9. 相关文档

- [architecture.md](architecture.md) — 总体架构与目录约定
- [developer-guide.md](developer-guide.md) — 开发者流程（含新增插件完整步骤）
- [source-modules.md](source-modules.md) — 源码模块索引与调用链
