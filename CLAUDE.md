# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## 构建与测试

> **行为规范**：所有编译、测试与打包操作必须通过 `scripts/` 下的脚本完成（`build.sh`、`run_tests.sh`、`build/package.sh`），禁止直接调用 `cmake`/`ninja`/`ctest` 等底层命令；脚本内部已封装 Conan 安装、依赖解析与生成器配置。跑单个用例也用 `run_tests.sh --regex`，不要 `cd build/ && ctest`。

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

- **Master**（`dcp_master`）：通过 `MasterHttpGateway` 接收北向 HTTP 请求，通过 `WorkerControlGateway` 接收 Worker 注册与快照；按 `route_key` 选择 Worker，不直接管理插件进程。
- **Worker**（`dcp_worker`）：通过 `PluginRegService` 接收插件 `RegisterPlugin` 注册，反向 Handshake 后将 `route_key` 与 `instance_id` 写入 `PluginRuntimeDirectory`；运行信息写入 `plugin_runtime.db`。Worker 不扫描、解压或拉起插件进程。
- **Plugin Process**：独立进程实现 `PluginRuntimeService`。传统插件由 `dcp_plugin_host` 承载；Model 插件由 `dcp_model_host` 读取 `plugin.db` 获得 `plugin_id`，加载预编译算法动态库后主动注册。
- **Standalone**（`dcp_standalone`）：同进程组合 Master 与 `WorkerComponent`，复用相同的注册、路由和执行链路。

### 模块库依赖

```
dcp_common (静态库，Proto + 共享模型/接口 + 网络工具；不含插件 .cpp)
├── dcp_master_core → dcp_master (可执行文件，不依赖插件运行时)
├── dcp_plugin (插件子系统框架：SDK 头 + 框架宿主)
│   ├── dcp::plugin_sdk (header-only INTERFACE 库，SDK 头单一事实源)
│   └── dcp_plugin_host (可执行文件：框架宿主，dlopen 插件 .so + plugin.yaml 解析 + brpc 服务)
├── dcp_worker_core → dcp_worker (可执行文件；含 PluginRegService/PluginRuntimeDirectory + 运行信息持久化)
├── dcp_standalone_core → dcp_standalone (可执行文件)
└── dcp_model_host (Model 插件宿主：查询 plugin.db 并加载预编译算法动态库)
```

`src/plugins/` 收敛插件子系统框架：SDK 头（`IPlugin`（含 `PluginManifest` struct）/`PluginConstants`/`PluginMeta`）
由 `dcp::plugin_sdk`（header-only）安装给外部插件作者；框架宿主 .cpp 在 `src/plugins/Host/`（`dcp_plugin_host`，含 plugin.yaml 解析），
Worker 侧管理实现在 `src/worker/PluginManager/`（编入 `dcp_worker_core`）。
Model 包的 `model_info.json` 解析、数据库匹配和动态库加载由 `src/plugins/ModelHost/` 负责。源码树内
`#include "plugins/xxx.h"` 经 include 路径 `src/` 解析到 `src/plugins/`。

关键约束：
- 所有 Proto 文件在 `src/common/Protocol/` 由 `dcp_common` 统一编译，避免重复符号
- 算法源码在 `plugins/<name>/`，不直接链接到 master/worker；通过独立插件进程接入
- Worker 不依赖 `dcp_master_core`（仅跨模块集成测试可例外）
- **Master 不直接管理插件**：`dcp_master` / `dcp_master_core` 不依赖插件宿主或 `dcp_worker_core`。插件通过 `RegisterPlugin` 向 Worker 注册；`dcp_standalone` 仅因同进程组合 Master 与 Worker 而同时装配这些组件。

### Proto 定义

| Proto 文件 | Package | 用途 |
|---|---|---|
| `src/common/Protocol/Common/operation_status.proto` | `dcp.v1` | 通用操作状态码 |
| `src/common/Protocol/Common/plugin_descriptor.proto` | `dcp.v1` | 插件描述符 |
| `src/common/Protocol/MasterWorker/worker_control.proto` | `dcp.v1` | Worker 注册、快照协议 |
| `src/common/Protocol/MasterWorker/worker_execution.proto` | `dcp.v1` | Master → Worker 任务执行 |
| `src/master/Protocol/master_http.proto` | `dcp.v1` | Master 北向 HTTP 协议 |
| `src/common/Protocol/WorkerPlugin/plugin_runtime.proto` | `dcp.plugin.v1` | Worker ↔ Plugin Process 执行协议 |
| `src/common/Protocol/WorkerPlugin/plugin_registration.proto` | `dcp.worker.v1` | Plugin → Worker 注册、续租与注销协议 |

### 依赖管理

依赖由 Conan 2 统一管理，依赖声明在 `conanfile.py`，brpc 自建 recipe 在 `conan/recipes/brpc/`。CMake 通过 `cmake/DcpDependencies.cmake` 调用 Conan 的 `find_package(CONFIG)` 解析依赖。核心依赖：brpc、protobuf、gflags、yaml-cpp、OpenSSL、leveldb、zlib、nlohmann_json。`dcp::` 别名（`dcp::brpc`、`dcp::gflags`、`dcp::yaml_cpp`）统一使用。protoc 由 Conan 的 `protobuf::protoc` 提供。构建时 `scripts/build.sh` 自动执行 `conan install`，aarch64 走 `conan/profiles/aarch64`。离线构建用 `--cache-restore` 从 Conan cache tarball 恢复依赖。

### 插件包结构

每个传统插件包包含 `plugin.yaml` 和独立进程可执行文件，由 `PluginManifest` 解析清单。`route_key` 由
`IPlugin::GetRouteKey()` 在代码中自声明；ModelHost 从 `plugin.db` 解析 `plugin_id`，并生成
`route_key = model/{plugin_id}`。插件进程由部署脚本拉起并主动向 Worker 注册，Worker 不负责拉起插件进程。

```
build/debug/plugins/bellhop/
├── plugin.yaml
└── bin/dcp_plugin_bellhop
```

## 编码规范摘要

AGENTS.md 中有完整规范，这里只列关键点：

- C++17，CMake 3.16+，Ninja 构建
- 命名：类/函数 PascalCase，变量 camelCase，成员 `m_` 前缀，枚举值 `k` 前缀
- 构建产物命名：可执行文件与动态库一律 snake_case（如 `dcp_master`、`dcp_plugin_host`、`dcp_model_host`），禁止 PascalCase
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
3. 算法注册通过插件进程启动后向 Worker 发送 `RegisterPlugin` RPC 完成；`plugin.yaml` 声明算法名供 manifest 校验
