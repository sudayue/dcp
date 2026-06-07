# DCP 开发者指南

## 1. 开发模型

| 模型 | 加载方式 | 适用场景 |
|------|----------|----------|
| **Model A（独立进程）** | 插件编译为可执行文件，继承 `PluginServiceBase`，`RunPluginMain<>()` 启动 | 生产环境，进程隔离 |
| **Model B（.so 动态库）** | 插件编译为 `.so`，实现 `IPlugin` 接口，`GenericDylibPlugin` + `dcp_configure_plugin()` 零代码适配 | 单机/低延迟 |

## 2. 关键目录

```
src/common/plugin/   # 插件框架：PluginServiceBase、PluginMainHelper、PluginRuntimeManager
src/common/          # 公共 proto、模型、执行器、算法注册表、配置解析
src/master/          # Master 服务代码
src/worker/          # Worker 服务代码
src/standalone/      # 单机模式入口
plugins/             # 插件源码与清单
test/                # 测试
docs/                # 项目文档
```

## 3. 新增插件（Model A：独立进程）

### 3.1 创建插件目录

```
plugins/<name>/
├── plugin.yaml
├── CMakeLists.txt
└── src/
    ├── <Name>PluginService.h
    ├── <Name>PluginService.cpp
    └── <Name>PluginMain.cpp
```

### 3.2 编写 plugin.yaml

```yaml
plugin_id: <name>
plugin_version: "1.0.0"
protocol_version: 2
display_name: <Name> Plugin
entry: bin/dcp_plugin_<name>
algorithms:
  - <algo-name>
default_timeout_ms: 60000
enabled: true
```

### 3.3 实现插件服务

继承 `PluginServiceBase`，只需实现 `Execute()`：

```cpp
#include "plugin/PluginServiceBase.h"
#include "plugin/PluginConstants.h"
#include <brpc/closure_guard.h>

namespace dcp {
class MyPluginServiceImpl : public PluginServiceBase {
public:
    explicit MyPluginServiceImpl(const PluginManifest& manifest);
    void Execute(google::protobuf::RpcController* controller,
                 const dcp::plugin::v1::PluginExecuteRequest* request,
                 dcp::plugin::v1::PluginExecuteResponse* response,
                 google::protobuf::Closure* done) override;
};

void MyPluginServiceImpl::Execute(
    google::protobuf::RpcController* controller,
    const dcp::plugin::v1::PluginExecuteRequest* request,
    dcp::plugin::v1::PluginExecuteResponse* response,
    google::protobuf::Closure* done) {
    (void)controller;
    brpc::ClosureGuard guard(done);

    // 校验算法名 → 执行业务逻辑 → 设置 response
    // 结果写入 response->mutable_result()->set_result(data)
    response->set_code(kPluginErrorOk);
}
}  // namespace dcp
```

**基类已提供**：`Handshake()`（校验协议版本并返回 manifest 元信息）、`HealthCheck()`（直接返回 ok）。

### 3.4 编写入口

```cpp
// <Name>PluginMain.cpp
#include "MyPluginService.h"
#include "plugin/PluginMainHelper.h"

int main(int argc, char* argv[]) {
    return dcp::RunPluginMain<dcp::MyPluginServiceImpl>(argc, argv);
}
```

`RunPluginMain` 自动完成：plugin.yaml 加载 → 构造 Service → 注册到 brpc::Server → 动态端口绑定 → 通知父进程 → 阻塞服务。

### 3.5 CMakeLists.txt

```cmake
add_executable(dcp_plugin_<name>
    src/<Name>PluginService.cpp
    src/<Name>PluginMain.cpp
)

target_include_directories(dcp_plugin_<name>
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${PROJECT_SOURCE_DIR}/src/common
        ${PROJECT_SOURCE_DIR}/src/common/plugin
)

target_link_libraries(dcp_plugin_<name> PRIVATE dcp_common <name>_core)

set_target_properties(dcp_plugin_<name> PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/plugins/<name>/bin"
)

configure_file(
    ${CMAKE_CURRENT_SOURCE_DIR}/plugin.yaml
    ${PROJECT_BINARY_DIR}/plugins/<name>/plugin.yaml
    COPYONLY
)
```

在根 `CMakeLists.txt` 中添加 `add_subdirectory(plugins/<name>)`。

### 3.6 支持 Standalone 模式

在 `src/algorithm/CMakeLists.txt` 的 `DCP_ALGORITHM_REGISTRATION_SOURCES` 中添加算法注册源文件。

## 4. 新增插件（Model B：.so 动态库）

如果已有预编译算法 .so 库，可通过 `GenericDylibPlugin` + `dcp_configure_plugin()` 实现**零 C++ 代码**适配：

### 4.1 插件目录

```
plugins/<name>/
├── model_info.json     # 算法自描述文件
├── include/<algo>.h    # 算法头文件
├── lib/<algo>.so       # 预编译算法库
└── src/<algo>_algo.cpp # Mock 模式算法源码
```

### 4.2 model_info.json

```json
{
  "name": "Bellhop",
  "version": "V2.0.0",
  "institution": "Bellhop Acoustic Model",
  "calc_function_name": "RunBellhop",
  "dynamic_link_lib_name": "libbellhop_core.so",
  "function": ["tl", "ray"]
}
```

### 4.3 CMake 集成

```cmake
include(${PROJECT_SOURCE_DIR}/cmake/dcp_plugin_helpers.cmake)

# REAL 模式：使用预编译 .so
dcp_configure_plugin(ROOT "${CMAKE_CURRENT_SOURCE_DIR}/plugins/<name>")

# MOCK 模式：从源码编译
dcp_configure_plugin(ROOT "${CMAKE_CURRENT_SOURCE_DIR}/plugins/<name>" MOCK)
```

`dcp_configure_plugin()` 自动解析 `model_info.json`、生成 `plugin.yaml`、创建构建目标。

## 5. 插件 manifest 字段

| 字段 | 必填 | 类型 | 说明 |
|------|------|------|------|
| `plugin_id` | ✓ | string | 插件逻辑标识 |
| `plugin_version` | ✓ | string | 版本字符串 |
| `protocol_version` | ✓ | int | 协议版本号（当前为 2） |
| `display_name` | ✓ | string | 展示名称 |
| `entry` | | string | 可执行文件相对路径（Model A） |
| `library` | | string | 动态库相对路径（Model B，与 `entry` 二选一） |
| `algorithms` | ✓ | string[] | 算法名列表 |
| `default_timeout_ms` | | int | Execute 默认超时（毫秒），默认 30000 |
| `enabled` | | bool | 是否启用，默认 true |

## 6. 协议与错误码

协议定义：`src/common/proto/plugin_runtime.proto`。错误码：`src/common/plugin/PluginConstants.h`。

| 常量 | 值 | 含义 |
|------|----|------|
| `kPluginErrorOk` | 0 | 成功 |
| `kPluginErrorBusinessError` | 2001 | 算法执行失败 |
| `kPluginErrorProtocolMismatch` | 4001 | Handshake 协议版本不匹配 |
| `kPluginErrorUnknownAlgorithm` | 4004 | 未知算法 |
| `kPluginErrorTransportError` | 7001 | 传输层错误 |

## 7. 编译与测试

```bash
./bin/build.sh debug                       # 全量编译
./bin/run_tests.sh                         # 全部测试
./bin/run_tests.sh --suite plugin          # 插件相关测试
cmake --build build/debug --target dcp_plugin_<name>  # 单独构建插件
```

## 8. 代码约束

- Worker 不直接链接算法实现
- 算法执行通过插件进程（分布式）或 AlgorithmRegistry（单机）完成
- Master 不感知插件内部实现
- 插件服务继承 `PluginServiceBase`，入口使用 `RunPluginMain`
- 配置统一使用 YAML（`config/dcp.yaml`），不引入新的 gflags
- 作业请求通过 `plugin_id`（SHA256）或 catalog `id` 路由，不再使用 `algorithm` 字符串路由

## 9. 新增依赖

新增系统/第三方库时：在 `docker/Dockerfile.build` 中安装，在 `cmake/DcpDependencies.cmake` 中 `find_package` 并统一为 `dcp::` 风格别名。详见 [adding-dependencies.md](adding-dependencies.md)。

## 相关文档

- [architecture.md](architecture.md) — 系统架构与插件协议
- [config-reference.md](config-reference.md) — YAML 配置参考
- [adding-dependencies.md](adding-dependencies.md) — 新增依赖说明
