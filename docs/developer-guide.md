# DCP 开发者指南

## 1. 当前开发模型

- Master / Worker 主体服务
- Plugin Process 独立算法进程（brpc 通信）
- Standalone 单机模式（进程内执行，复用 MasterServiceImpl）

**禁止事项**：不要再新增 `dlopen`、`.so` 插件接口、`dcp_plugin_*` C ABI。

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
protocol_version: 1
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
[plugin-architecture.md §8.2](plugin-architecture.md#82-新增算法单机模式注册)。

## 4. 插件 manifest 字段

| 字段 | 必填 | 说明 |
|------|------|------|
| `plugin_id` | ✓ | 插件逻辑标识，需与 Handshake 返回一致 |
| `plugin_version` | ✓ | 版本字符串 |
| `protocol_version` | ✓ | 协议版本号（当前为 1） |
| `display_name` | ✓ | 展示名称 |
| `entry` | ✓ | 可执行文件相对路径 |
| `algorithms` | ✓ | 算法名列表 |
| `default_timeout_ms` | | Execute 默认超时（毫秒），默认 30000 |
| `enabled` | | 是否启用，默认 true |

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
