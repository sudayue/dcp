# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## 构建与测试

```bash
# 构建（默认 debug）
./scripts/build.sh [debug|release|clean]

# 运行全部测试
./scripts/run_tests.sh [debug|release]

# 按模块/层级运行测试
./scripts/run_tests.sh --suite common       # dcp_common_* 测试
./scripts/run_tests.sh --suite master       # dcp_master_* 测试
./scripts/run_tests.sh --suite worker       # dcp_worker_* 测试
./scripts/run_tests.sh --suite bellhop      # dcp_bellhop_* 测试
./scripts/run_tests.sh --suite plugin       # 插件相关测试
./scripts/run_tests.sh --suite http-e2e     # HTTP 端到端测试
./scripts/run_tests.sh --suite unit         # 所有单元测试
./scripts/run_tests.sh --suite integration  # 所有集成测试
./scripts/run_tests.sh --suite system       # 所有系统测试

# 按正则匹配运行测试
./scripts/run_tests.sh --regex '^dcp_master_.*'

# 生成 gtest XML 报告
./scripts/run_tests.sh --xml

# 仅列出匹配的测试（不执行）
./scripts/run_tests.sh --suite master --list

# 打包
./scripts/build/package.sh distributed [debug|release]
./scripts/build/package.sh standalone [debug|release]
```

手动构建（Ninja 生成器）：

```bash
cmake -S . -B build/debug -G Ninja -DCMAKE_BUILD_TYPE=Debug -DBUILD_TESTING=ON
cmake --build build/debug -j"$(nproc)"
```

## 架构

DCP（Distributed Computing Platform）是基于 brpc 的分布式计算调度平台，C++17 + CMake + Ninja。

### 三层进程架构

```
Client --HTTP--> Master --brpc--> Worker --brpc--> Plugin Process
```

- **Master**（`dcp_master`）：接收 HTTP 请求，管理作业生命周期，根据算法选择 Worker，维护 `workers.list` 命名服务。核心类：`MasterApp` → `MasterServiceImpl` → `JobRuntime`。**Master 不直接管理插件**，不持有 `PluginRegService`、`PluginRegistry`，插件注册/元数据/catalog 匹配均由 Worker 侧负责
- **Worker**（`dcp_worker`）：扫描插件包目录（解压 ZIP、加载元数据）；插件进程自启动后经 `RegisterModel` RPC 向其注册，Worker 反连插件做 Handshake 验证并建立 `route_key → 端口` 路由（`PluginRegistry`）与元数据（SQLite `plugins` 表，通过 `WorkerComponent::SavePlugin`/`DeletePlugin` 持久化）；接收 Master 下发的 `ExecuteJob` 并通过 Execute RPC 转发给插件执行。核心类：`WorkerApp` → `WorkerServiceImpl` → `PluginRuntime`
- **Plugin Process**（独立 brpc 进程）：实现 `PluginRuntimeService`（Handshake / Execute / HealthCheck），封装具体算法。启动后通过 `RegisterModel` RPC 向 Worker 侧自注册。框架宿主 `dcp_plugin_host`（`src/plugins/Host/`）dlopen 源码构建插件 .so 并包装为 brpc 服务；ZIP 算法包由 `dcp_model_manager`（`src/plugins/ModelManager/`）直接 dlopen 预编译算法 .so（不经 IPlugin 桥接）
- **Standalone**（`dcp_standalone`）：单机模式，同进程内组合 Master + Worker 角色。Master 侧复用 `MasterServiceImpl`，并通过 `shared_ptr` 直接注入 `WorkerComponent`（其同时实现 `JobExecutor` 接口，路由到插件容器）；Worker 侧通过 `WorkerComponent` 持有 `PluginRegService`（接收插件注册 RPC）、`PluginRegistry`（`route_key → port` 路由表），元数据通过 SQLite `plugins` 表持久化（`SavePlugin`/`DeletePlugin`/`GetPluginsInfo`）。算法由模型管理插件通过 `RegisterModel` RPC 注册

### 模块库依赖

```
dcp_common (静态库，Proto + 共享模型/接口 + 网络工具；不含插件 .cpp)
├── dcp_master_core → dcp_master (可执行文件，不依赖插件运行时)
├── dcp_plugin (插件子系统框架：SDK 头 + 框架宿主)
│   ├── dcp::plugin_sdk (header-only INTERFACE 库，SDK 头单一事实源)
│   └── dcp_plugin_host (可执行文件：框架宿主，dlopen 插件 .so + plugin.yaml 解析 + brpc 服务)
├── dcp_worker_core → dcp_worker (可执行文件；含 plugin_manager/：PluginRegService/PluginRegistry/PluginRuntime/PluginZipExtractor + SQLite 元数据持久化)
├── dcp_standalone_core → dcp_standalone (可执行文件)
└── src/plugins/ModelManager/ (ZIP 算法包宿主 dcp_model_manager：ModelLoader 直接 dlopen 预编译算法 .so)
```

`src/plugins/` 收敛插件子系统框架：SDK 头（`IPlugin`（含 `PluginManifest` struct）/`PluginConstants`/`PluginMeta`）
由 `dcp::plugin_sdk`（header-only）安装给外部插件作者；框架宿主 .cpp 在 `src/plugins/Host/`（`dcp_plugin_host`，含 plugin.yaml 解析），
Worker 侧管理 .cpp 在 `src/worker/plugin_manager/`（编入 `dcp_worker_core`，含 ZIP 解压 `PluginZipExtractor`）。
ZIP 算法包机制（model_info.json 解析 / SHA256 / catalog）由 `src/plugins/ModelManager/`
（`dcp_model_manager` 内联 ModelLoader）独占；源码构建插件（bellhop/demo_model）自带 IPlugin .so。源码树内
`#include "plugins/xxx.h"` 经 include 路径 `src/` 解析到 `src/plugins/`。

关键约束：
- 所有 Proto 文件在 `src/common/proto/` 由 `dcp_common` 统一编译，避免重复符号
- 算法源码在 `plugins/<name>/`，不直接链接到 master/worker；通过独立插件进程接入
- Worker 不依赖 `dcp_master_core`（仅跨模块集成测试可例外）
- **Master 不直接管理插件**：`dcp_master` / `dcp_master_core` 不依赖 `dcp_plugin_host`/`dcp_worker_core`，不持有 `PluginRegService`、`PluginRegistry`。插件注册（`RegisterModel` RPC）、catalog JSON 匹配、元数据存储（SQLite `plugins` 表）均为 Worker 侧职责。`dcp_standalone` 中这些组件属于 `WorkerComponent`（Worker 角色），仅因 Standalone 同进程组合 Master+Worker 而共存于同一二进制

### Proto 定义

| Proto 文件 | Package | 用途 |
|---|---|---|
| `src/common/proto/scheduler.proto` | `dcp.v1` | Master/Worker 共用消息、WorkerService 定义 |
| `src/common/proto/MasterHttp.proto` | `dcp.v1` | MasterHttpService（北向 HTTP + 南向 RPC） |
| `src/common/proto/plugin_runtime.proto` | `dcp.plugin.v1` | Worker ↔ Plugin Process 协议 |
| `src/common/proto/plugin_registry.proto` | `dcp.standalone.v1` | Plugin → Worker 注册协议（RegisterModel RPC），Worker 侧 `PluginRegService` 实现 |

### 依赖管理

依赖由 Conan 2 统一管理，依赖声明在 `conanfile.py`，brpc 自建 recipe 在 `conan/recipes/brpc/`。CMake 通过 `cmake/DcpDependencies.cmake` 调用 Conan 的 `find_package(CONFIG)` 解析依赖。核心依赖：brpc、protobuf、gflags、yaml-cpp、OpenSSL、leveldb、zlib、nlohmann_json。`dcp::` 别名（`dcp::brpc`、`dcp::gflags`、`dcp::yaml_cpp`）统一使用。protoc 由 Conan 的 `protobuf::protoc` 提供。构建时 `scripts/build.sh` 自动执行 `conan install`，aarch64 走 `conan/profiles/aarch64`。离线构建用 `--cache-restore` 从 Conan cache tarball 恢复依赖。

### 插件包结构

每个插件包根目录包含 `plugin.yaml` + `bin/<可执行文件>`，由 `PluginManifest` 解析 `plugin.yaml`。route_key 由 `IPlugin::GetRouteKey()` 在代码中自声明（不放入 plugin.yaml）；`dcp_model_manager` 管理的 ZIP 算法包使用系统生成的 `route_key = model/{catalog_id}`。插件进程（`dcp_plugin_host`）由启动脚本/Docker entrypoint 拉起，启动后经 `RegisterModel` RPC 向 Worker 注册——Worker 不负责拉起插件进程。

```
build/debug/plugins/bellhop/
├── plugin.yaml
└── bin/dcp_plugin_bellhop
```

## 编码规范摘要

AGENTS.md 中有完整规范，这里只列关键点：

- C++17，CMake 3.16+，Ninja 构建
- 命名：类/函数 PascalCase，变量 camelCase，成员 `m_` 前缀，枚举值 `k` 前缀
- 构建产物命名：可执行文件与动态库一律 snake_case（如 `dcp_master`、`dcp_plugin_host`、`dcp_model_manager`），禁止 PascalCase
- Include 顺序：对应头文件 → 标准库 → 第三方库 → 项目内部
- 缩进 4 空格，行宽 120，函数大括号换行
- 函数超过 50 行时，按功能职责拆分为更小的私有方法或辅助函数
- 注释使用中文（物理公式除外），Doxygen 风格
- 禁止裸指针管理内存、禁止 `#define` 常量、禁止 C 风格数组
- 变量名必须语义明确，禁止无意义单字母（循环计数器 `i/j/k` 除外）
- Commit 格式：`<type>(<scope>): <描述>`，使用中文
- Commit 日志禁止包含任何 AI Agent 相关记录（如 Co-Authored-By、Generated by 等）

## 新增算法

1. 在 `plugins/<name>/` 创建插件包：`plugin.yaml` + 算法源码 + `IPlugin` 实现（必须覆盖 `GetRouteKey()` 自声明 route_key）
2. 在 `plugins/<name>/CMakeLists.txt` 中定义算法库和插件动态库
3. 算法注册通过插件进程启动后向 Worker 发送 `RegisterModel` RPC 完成；`plugin.yaml` 声明算法名供 manifest 校验
