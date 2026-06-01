# DCP 开发者指南

## 1. 当前开发模型

- Master / Worker 主体服务
- Plugin Process 独立算法进程（brpc 通信）
- Standalone 单机模式（进程内执行，复用 MasterServiceImpl）

**插件模型选择**：当前支持两种插件接入模型——根据场景选择：
- **Model A（独立进程）**：插件编译为独立可执行文件，继承 `PluginServiceBase`，通过 `RunPluginMain<>()` 启动。推荐用于生产环境，提供完整进程隔离。
- **Model B（.so 动态库）**：插件编译为 `.so`，实现 `IPlugin` 接口并通过 `DCP_EXPORT_PLUGIN` 宏导出。可通过 `PluginRuntimeDylib`（进程内）或 `PluginHost`（进程外 dlopen）加载。适合单机/低延迟场景。
详见 [plugin-architecture.md §2](plugin-architecture.md#2-插件模型-bso-动态库插件)。

## 2. 关键目录

```text
src/common/plugin/  # 插件框架：PluginServiceBase、PluginMainHelper、PluginRuntimeManager 等
src/common/         # 公共 proto、共享模型、执行器、算法注册表
src/master/         # Master 服务代码
src/worker/         # Worker 服务代码
src/standalone/     # 单机模式入口
src/algorithm/      # 算法核心库（含 bellhop_core）与 dcp_algorithm_registrations 聚合库
plugins/            # 插件源码与清单（如 plugins/bellhop）
test/               # 测试
docs/               # 项目文档
```

## 3. 新增插件（简化流程）

得益于 `PluginServiceBase` 和 `PluginMainHelper`，新增插件只需约 80 行业务代码。

### 3.1 创建插件目录

```text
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
entry: bin/dcp_plugin_<name>            # Model A：独立可执行文件
# library: lib/libdcp_<name>_plugin.so   # Model B：动态库（二选一）
algorithms:
  - <algo-name>
default_timeout_ms: 60000
enabled: true
```

### 3.3 实现插件服务

继承 `PluginServiceBase`，只需实现 `Execute()`：

```cpp
// <Name>PluginService.h
#include "plugin/PluginServiceBase.h"

namespace dcp {
class MyPluginServiceImpl : public PluginServiceBase {
public:
    explicit MyPluginServiceImpl(const PluginManifest& manifest);
    void Execute(google::protobuf::RpcController* controller,
                 const dcp::plugin::v1::PluginExecuteRequest* request,
                 dcp::plugin::v1::PluginExecuteResponse* response,
                 google::protobuf::Closure* done) override;
};
}

// <Name>PluginService.cpp
#include "MyPluginService.h"
#include "plugin/PluginConstants.h"
#include <brpc/closure_guard.h>

namespace dcp {

MyPluginServiceImpl::MyPluginServiceImpl(const PluginManifest& manifest)
    : PluginServiceBase(manifest) {}

void MyPluginServiceImpl::Execute(
    google::protobuf::RpcController* controller,
    const dcp::plugin::v1::PluginExecuteRequest* request,
    dcp::plugin::v1::PluginExecuteResponse* response,
    google::protobuf::Closure* done) {
    (void)controller;
    brpc::ClosureGuard guard(done);

    // 校验算法名（遍历 GetManifest().algorithms）
    // 校验必填参数（output_dir、payload_json）
    // 执行算法逻辑
    // 构造 AlgorithmResult，设置 response->code / message
}

}  // namespace dcp
```

**基类已提供**：`Handshake()`（校验协议版本并返回 manifest 元信息）、`HealthCheck()`（直接返回 ok）。无需在子类中重复这些代码。

### 3.4 编写入口

```cpp
// <Name>PluginMain.cpp
#include "MyPluginService.h"
#include "plugin/PluginMainHelper.h"

int main(int argc, char* argv[]) {
    return dcp::RunPluginMain<dcp::MyPluginServiceImpl>(argc, argv);
}
```

`RunPluginMain` 自动完成：gflags 解析 → plugin.yaml 加载 → 构造 Service → 注册到 brpc::Server → 动态端口绑定 → 通知父进程 → 阻塞服务。

### 3.5 配置 CMakeLists.txt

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

### 3.6 接入构建系统

在根 `CMakeLists.txt` 中 `src/` 之后加入：
```cmake
add_subdirectory(plugins/<name>)
```

### 3.7（可选）支持单机模式

如需在 Standalone 模式下运行，创建算法注册文件并在 `src/algorithm/CMakeLists.txt` 的
`DCP_ALGORITHM_REGISTRATION_SOURCES` 中添加该源文件。详见
[plugin-architecture.md §9.2](plugin-architecture.md#92-新增算法单机模式注册)。

### 3.8 新增 .so 动态库插件（零代码模式）

如果已有预编译算法 .so 库，可通过 `GenericDylibPlugin` + `dcp_configure_plugin()` 实现**零 C++ 代码**适配，
只需提供 `model_info.json`。

#### 插件目录结构

```text
plugins/<name>/
├── model_info.json          # 算法自描述文件（必须）
├── include/<algo>.h         # 算法头文件
├── lib/<algo>.so            # 预编译算法库（REAL 模式）
└── src/<algo>_algo.cpp      # Mock 模式算法源码
```

#### model_info.json 格式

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

> 字段映射关系详见 [plugin-architecture.md §2.4](plugin-architecture.md#24-genericdylibplugin零代码适配)。

#### CMake 集成

```cmake
include(${PROJECT_SOURCE_DIR}/cmake/dcp_plugin_helpers.cmake)

# REAL 模式：使用预编译 .so（lib/<algo>.so 存在时自动选择）
dcp_configure_plugin(ROOT "${CMAKE_CURRENT_SOURCE_DIR}/plugins/<name>")

# MOCK 模式：从 src/*_algo.cpp 编译（lib/<algo>.so 不存在时自动回退，或显式指定）
dcp_configure_plugin(ROOT "${CMAKE_CURRENT_SOURCE_DIR}/plugins/<name>" MOCK)
```

`dcp_configure_plugin()` 自动完成：
- 解析 `model_info.json`
- 生成 `plugin.yaml` + `plugin_info.txt`
- 创建 `dcp_<plugin_id>_plugin` 构建目标（链接 `GenericDylibPlugin` + `dcp::plugin_sdk`）
- 输出到 `build/<mode>/plugins/<plugin_id>/lib/`

#### 参考示例

| 插件 | 模式 | 说明 |
|------|------|------|
| `plugins/demo_model/` | MOCK | 端到端验证，`src/demo_algo.cpp` 模拟算法 |
| `plugins/Ram_linux_lib_ZHC/` | REAL | 中海潮声场计算，ARM64 预编译库 |

详细说明见 [plugin-architecture.md §2.4](plugin-architecture.md#24-genericdylibplugin零代码适配)。

## 4. 插件 manifest 字段

| 字段 | 必填 | 类型 | 说明 |
|------|------|------|------|
| `plugin_id` | ✓ | string | 插件逻辑标识，需与 Handshake 返回一致 |
| `plugin_version` | ✓ | string | 版本字符串 |
| `protocol_version` | ✓ | int | 协议版本号（当前为 2），须与 `PluginConstants.h` 一致 |
| `display_name` | ✓ | string | 展示名称 |
| `entry` | | string | 可执行文件相对路径（Model A 独立进程模式使用） |
| `library` | | string | 动态库文件相对路径（Model B .so 模式使用，与 `entry` 二选一） |
| `algorithms` | ✓ | string[] | 算法名列表，全局不可重复 |
| `default_timeout_ms` | | int | Execute 默认超时（毫秒），默认 30000 |
| `num_threads` | | int | 默认计算线程数，入参未指定时使用，默认 1 |
| `max_result_size_mb` | | int | 结果大小上限（MB），超过则拒绝返回，0 表示不限制，默认 32 |
| `enabled` | | bool | 是否启用，默认 true |

## 5. 协议与错误码

插件协议定义在 `src/common/proto/plugin_runtime.proto`。错误码常量统一使用
`src/common/plugin/PluginConstants.h`：

| 常量 | 值 | 含义 |
|------|----|------|
| `kPluginErrorOk` | 0 | 成功 |
| `kPluginErrorBusinessError` | 2001 | 算法执行失败 |
| `kPluginErrorProtocolMismatch` | 4001 | Handshake 协议版本不匹配 |
| `kPluginErrorUnknownAlgorithm` | 4004 | 未知算法 |
| `kPluginErrorMissingParam` | 4005 | 缺少必要参数 |
| `kPluginErrorTransportError` | 7001 | 传输层错误 |

## 6. 编译与测试

```bash
./bin/build.sh debug          # 全量编译
./bin/run_tests.sh            # 全部测试
./bin/run_tests.sh --suite plugin  # 插件相关测试
```

关键测试：
- `dcp_common_plugin_runtime_manager_test` — 插件运行时管理
- `dcp_worker_plugin_integration_test` — Worker 与插件集成
- `dcp_standalone_integration_test` — 单机模式集成

## 7. 代码约束

- Worker 不直接链接算法实现
- 算法执行通过插件进程（分布式）或 AlgorithmRegistry（单机）完成
- Master 不感知插件内部实现
- 插件协议改动优先通过 `plugin_runtime.proto` 管理
- 所有插件服务继承 `PluginServiceBase`，使用 `PluginConstants` 常量
- 入口统一使用 `RunPluginMain`，不手写 gflags/brpc 样板

## 8. 推荐调试顺序

1. 单独构建插件目标：`cmake --build build/debug --target dcp_plugin_<name>`
2. 确认 `build/debug/plugins/<name>/plugin.yaml` 生成
3. 启动 Worker，观察插件握手日志
4. 调用 `GET /api/v1/algorithms` 检查算法是否可见
5. 运行集成测试验证

## 9. 新增依赖

新增系统/第三方库时：在 `docker/Dockerfile.build` 中安装，在
`cmake/DcpDependencies.cmake` 中 `find_package` 并统一为 `dcp::` 风格别名。
详见 **[新增依赖说明](adding-dependencies.md)**。
