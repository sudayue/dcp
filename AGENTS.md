# AGENTS.md

## 项目概述

DCP（Distributed Computing Platform）是基于 brpc 的分布式计算调度平台，
采用 Master + Worker + Plugin Process 三层架构。

- **Master**：接收北向 HTTP 请求，管理作业生命周期，调度 Worker 执行
- **Worker**：加载插件包元数据，接收插件 `RegisterModel` 注册并反连 Handshake 验证，维护 `route_key → 端口` 路由表，转发算法执行（Worker 不拉起插件进程，插件自启动后向其注册）
- **Plugin Process**：独立进程实现 `PluginRuntimeService` brpc 协议，封装具体算法
- **Standalone**：单机模式，复用 MasterServiceImpl + WorkerComponent，同进程组合 Master+Worker

### 技术栈

- C++17、CMake 3.16+、Ninja 构建系统
- brpc（RPC 框架）、protobuf（序列化）、gflags（配置）
- yaml-cpp（插件清单解析）、Eigen / nlohmann-json（算法库）
- GTest + CTest（测试框架）

### 核心依赖

依赖由 Conan 2 统一管理（`conanfile.py` 声明，brpc 自建 recipe 在 `conan/recipes/brpc/`），CMake 通过
`cmake/DcpDependencies.cmake` 调用 Conan 的 `find_package(CONFIG)` 解析依赖并配置 `dcp::` 别名：

| 依赖 | 别名 | 用途 |
|------|------|------|
| brpc | `dcp::brpc` | RPC 框架 |
| protobuf | `protobuf::libprotobuf` | 序列化 + brpc 服务桩 |
| gflags | `dcp::gflags` | 命令行参数 |
| yaml-cpp | `dcp::yaml_cpp` | plugin.yaml 解析 |
| OpenSSL | `OpenSSL::SSL/Crypto` | brpc 传输层 |

### 目录结构

```text
dcp/
├── src/
│   ├── common/        # 共享库 dcp_common（Proto、模型、插件、执行器）
│   │   └── Protocol/  # Proto 定义（Common/ + MasterWorker/ + WorkerPlugin/）
│   ├── master/        # Master 进程（dcp_master_core + dcp_master）
│   ├── worker/        # Worker 进程（dcp_worker_core + dcp_worker）
│   ├── standalone/    # 单机模式（dcp_standalone_core + dcp_standalone）
│   └── algorithm/     # 算法源码（bellhop_core 共享库）
├── plugins/           # 插件包（含 plugin.yaml + 独立进程可执行文件）
│   └── bellhop/       # Bellhop 插件示例
├── test/              # 测试（按模块+层级组织）
├── config/            # 运行时配置文件
├── resources/         # 版本化资源
│   └── db/            # 插件权威数据库基线（plugin_schema.sql + plugin_data.sql）
├── cmake/             # CMake 模块（DcpDependencies.cmake、DcpWarnings.cmake）
├── conanfile.py       # Conan 2 依赖声明
├── conan/             # Conan 资产（profiles + 自建 recipes）
│   ├── profiles/      # Conan profile（amd64/aarch64）
│   └── recipes/       # 自建 Conan recipe（brpc）
├── scripts/           # 构建、测试、部署脚本
│   ├── ci/            # CI 校验脚本
│   └── deploy/        # systemd 部署单元与 dcpctl
├── docs/              # 项目文档
└── VERSION            # 统一版本号（当前 2.1.1）
```

### Proto 定义

| 文件 | Package | 用途 |
|------|---------|------|
| `src/common/Protocol/Common/operation_status.proto` | `dcp.v1` | 通用操作状态码 |
| `src/common/Protocol/Common/plugin_descriptor.proto` | `dcp.v1` | 插件描述符（类型、合约、模型/Host 详情） |
| `src/common/Protocol/MasterWorker/worker_control.proto` | `dcp.v1` | Master ↔ Worker 控制面（注册、快照上报） |
| `src/common/Protocol/MasterWorker/worker_execution.proto` | `dcp.v1` | Master → Worker 任务执行 |
| `src/common/Protocol/WorkerPlugin/plugin_registration.proto` | `dcp.worker.v1` | Plugin → Worker 注册与租约 |
| `src/common/Protocol/WorkerPlugin/plugin_runtime.proto` | `dcp.plugin.v1` | Worker ↔ Plugin Process 执行协议 |
| `src/master/Protocol/master_http.proto` | `dcp.v1` | MasterHttpService（北向 HTTP + 南向 RPC） |

## 编码风格规范

### 测试规范
- 测试文件命名：`<模块名>Test.cpp`（如 `ModelValidationTest.cpp`, `RpcJobExecutorTest.cpp`）
- 测试目标命名：`dcp_<模块>_<名称>_test`（如 `dcp_common_algorithm_registry_test`, `dcp_master_service_test`）
- 测试目录结构：`test/<模块>/[unit|integration|system]/`
- 测试用例应具有实际检测意义，验证边界条件、异常场景和核心逻辑
- 禁止"为写而写"的测试，每个测试必须验证具体的行为或属性
- 头文件不需要写测试用例，测试只关注实现文件的行为
- 集成测试中使用匿名命名空间 (`namespace { ... }`) 封装测试辅助代码

### Include 顺序规范
`#include` 指令按以下顺序排列，组间空一行：
1. **源文件对应的头文件**（使用 `""`）—— `.cpp` 文件第一个 include 必须是其对应的 `.h` 文件
2. **标准库/STL 头文件**（使用 `<>`）—— 如 `<string>`, `<memory>`, `<vector>` 等
3. **第三方库头文件**（使用 `<>`）—— 如 `<gtest/gtest.h>`, `<gflags/gflags.h>`, `<brpc/server.h>` 等
4. **项目内部头文件**（使用 `""`）—— 其他项目内头文件（包括 protobuf 生成的 `.pb.h`）

示例：
```cpp
// 1. 对应头文件（使用 ""）
#include "MasterApp.h"

// 2. 标准库（使用 <>）
#include <atomic>
#include <memory>
#include <string>

// 3. 第三方库（使用 <>）
#include <gflags/gflags.h>
#include <brpc/server.h>

// 4. 项目其他头文件（使用 ""）
#include "service/MasterServiceImpl.h"
#include "log/Log.h"
```

**同目录引用不加前缀**：被引用头文件与当前文件位于同一目录时，`#include` 直接写文件名，不加目录前缀；跨目录引用仍写相对 `src/` 的路径前缀。

| 场景 | 写法 |
|------|------|
| `LogConfig.cpp` 引用同目录 `LogConfig.h` | `#include "LogConfig.h"` |
| `LogConfig.h` 引用同目录 `Log.h` | `#include "Log.h"` |
| `MasterApp.cpp` 引用 `service/MasterServiceImpl.h`（跨目录） | `#include "service/MasterServiceImpl.h"` |

### 命名约定
| 类型 | 风格 | 示例 |
|------|------|------|
| 头文件/源文件 | PascalCase + `.h`/`.cpp` | `MasterApp.h`, `WorkerApp.cpp` |
| 类/结构体 | PascalCase | `MasterApp`, `WorkerServiceImpl` |
| 函数/方法 | PascalCase | `Start()`, `SubmitJob()` |
| 变量/参数 | camelCase | `numThreads`, `rayInfo` |
| 成员变量 | `m_` + camelCase | `m_port`, `m_masterServiceImpl` |
| 常量 | UPPER_SNAKE_CASE + `k` 前缀枚举值 | `MAX_SSP_POINTS`, `kRunning`, `kOk` |
| 枚举/枚举值 | PascalCase 枚举 + `k` + PascalCase 值 | `JobStatus::kRunning`, `ErrorCode::kNotFound` |
| 模板参数 | PascalCase + 前缀 | `TValue`, `O3D`, `R3D` |
| 命名空间 | lowercase | `dcp`, `dcp::v1`, `dcp::plugin::v1` |
| Proto 消息/字段 | PascalCase/underscore | `SubmitJobRequest`, `input_payload` |
| CMake 目标 | lowercase + 下划线 | `dcp_common`, `dcp_master_core` |
| 可执行文件/动态库产物 | snake_case（与 CMake 目标同名，禁止 PascalCase） | `dcp_master`, `dcp_model_host`, `dcp_plugin_host` |

### 变量命名语义规范
**所有变量名必须具有明确的语义含义**，禁止使用无意义的单字母或缩写（除非是数学公式中的标准符号或循环计数器）。

#### 命名原则
1. **清晰表达用途**：变量名应清楚表达其存储的数据或代表的概念
2. **避免单字母名称**：除循环计数器（`i`, `j`, `k`）和数学坐标（`x`, `y`, `z`）外，禁止使用单字母
3. **避免过度缩写**：除非是领域内广泛接受的缩写（如 `ssp` 表示 Sound Speed Profile）
4. **结构体成员也要有意义**：即使是紧凑的数据结构，成员名也应清晰表达含义

#### 示例对照
| ❌ 不推荐 | ✅ 推荐 | 说明 |
|----------|--------|------|
| `int n` | `int numAngles` | 数量 |
| `std::string s` | `std::string algorithm` | 算法名 |
| `auto* p` | `auto* jobRuntime` | 运行时指针 |
| `bool f` | `bool isStarted` | 状态标志 |
| `int t` | `int timeoutMs` | 超时时间 |

#### 允许的例外情况
- **循环计数器**：`i`, `j`, `k` 用于 for/while 循环
- **数学公式符号**：在实现已知物理公式时，可使用标准符号（如 `c` 表示声速，`rho` 表示密度）
- **临时变量**：极短期的临时变量可使用简短名称，但仍需有基本含义（如 `tmp`, `val`）

#### 结构体命名特别要求
结构体成员即使空间紧凑，也应使用完整单词或清晰的缩写：
```cpp
// ❌ 不推荐：成员名无意义
struct Options {
    int p;
    std::string d;
};

// ✅ 推荐：成员名清晰表达含义
struct Options {
    int port;              ///< 监听端口
    std::string outputDir; ///< 输出目录
};
```

### 注释风格
- 使用 **Doxygen 风格**块注释
- 函数/方法前使用 `@brief`, `@param`, `@return`, `@throws` 等标签
- 所有注释使用**中文**（物理公式和原有英文注释除外）

```cpp
/**
 * @brief 计算声速剖面插值
 * @param depth 深度（米）
 * @param range 距离（米）
 * @return 声速值（m/s）
 * @throws std::invalid_argument 当深度超出范围时
 */
double GetSoundSpeed(double depth, double range) const;
```

### 头文件保护
- 统一使用传统 include guards
- 格式：`<PROJECT>_<MODULE>_<FILE>_H`，如 `DCP_MASTER_MASTER_APP_H`, `DCP_COMMON_PLUGIN_PLUGIN_MANIFEST_H`
- 禁止混用 `#pragma once` 与传统 guards

### 格式化
- 缩进：4 空格，不使用 Tab
- 行宽：120 字符
- 大括号：函数大括号换行，其他不换行
- 命名空间内不额外缩进
- 成员初始化列表：每项一行，逗号前置

### C++17 特性使用指南
- 使用 `std::unique_ptr` / `std::shared_ptr` 管理所有权
- 使用 `std::atomic` 进行线程安全的状态管理
- 使用 `std::filesystem` 进行文件系统操作（测试代码中已使用）
- 使用 `std::function` 封装可调用对象（如执行回调、事件处理器）
- 使用 `override` 标记虚函数重写
- 使用 `= default` / `= delete` 控制特殊成员函数
- 使用 `enum class` 替代 C 风格枚举
- 使用 `auto` 推导复杂类型（迭代器、模板返回值等）
- 使用 range-based for 循环
- 使用结构化绑定（`auto [key, value] = ...`）简化代码
- 使用 `std::string_view` 传递只读字符串参数

### 禁止事项
- 禁止使用裸指针进行内存管理（函数参数传递除外）
- 禁止使用 C 风格数组作为数据结构成员
- 禁止使用 `#define` 定义常量（使用 `inline constexpr` 或 `static constexpr`）
- 禁止在 `src/` 内直接链接 `src/algorithm`（算法通过独立插件进程接入）
- 禁止 Worker 直接依赖 dcp_master_core（仅跨模块集成测试可例外）

### 引入第三方库的标准
引入第三方库时应遵循以下标准：
1. **优先 header-only**: 减少编译依赖（如 Eigen、nlohmann/json）
2. **功能独特**: STL 无法替代
3. **质量可靠**: 广泛使用，活跃维护
4. **轻量级**: 避免引入重量级框架（如 Boost）
5. **Conan 托管**: 依赖库通过 `conanfile.py` 声明（ConanCenter 或自建 recipe），由 `DcpDependencies.cmake` 经 `find_package(CONFIG)` 解析

## 注释要求

### 行内注释
- 复杂算法逻辑必须有注释说明
- 物理公式注释需注明含义
- 禁止无意义注释（如 `// increment i`）

## Commit 规范

### 格式
```
<类型>(<范围>): <描述>

[可选的详细描述]
```

### 类型
| 类型 | 说明 |
|------|------|
| `feat` | 新功能 |
| `fix` | 修复 bug |
| `refactor` | 重构（非新功能，非 bug 修复） |
| `docs` | 文档变更 |
| `test` | 测试相关 |
| `chore` | 构建/工具/配置变更 |
| `style` | 代码格式化（不影响逻辑） |

### 示例
```
feat(core): 实现射线步进算法
fix(io): 修复.arr文件字节序问题
refactor(data): 使用std::vector替代裸指针数组
docs(api): 补充setup()函数文档
test(step): 添加步进算法单元测试
chore(cmake): 配置CMake支持C++17
```

### 语言
- Commit message 使用中文
- 代码注释使用中文（物理公式和原有英文注释除外）

## Agent 行为要求

- **所有与用户的交流使用中文**
- 代码中的注释使用中文（除物理公式和原有英文注释外）
- 错误信息使用中文
- **严格遵守当前任务边界**：围绕用户明确目标实施，不得因代码审查、关联搜索或个人判断而随意扩展修改范围
- **及时按目标收敛**：明确目标已经完成并通过必要验证后，应立即停止继续扩展检查和整改
- **额外问题先记录、后确认**：发现不属于当前目标但必须或推荐处理的问题时，不得直接修改；应在当前目标完成后列出问题、级别、影响和建议方案，由用户确认是否继续处理
- **阻塞问题单独说明**：若额外问题会直接阻止当前目标完成，应说明阻塞关系并请求用户决定，不得自行扩大任务范围
- **直接执行文件读写操作**：不要询问 Write Tool 和 Read Tool 的权限，直接执行文件读取和写入操作
- **禁止询问 "Permission required for Edit Tool"**：本项目中 Agent 拥有完全的读写权限，所有文件读写操作应直接执行，不得向用户请求确认
- 每个 Phase 完成后必须：
  1. 编写对应的测试代码验证接口准确性
  2. 确保所有已有测试通过
  3. 代码通过 clang-format 格式化
  4. 无编译警告（或警告已评估为可接受）
  5. **构建验证**：使用 `./scripts/build.sh` 编译，使用 `./scripts/run_tests.sh` 运行测试

### 构建与测试命令
```bash
# 构建（默认 debug 模式）
./scripts/build.sh [debug|release|clean]

# 运行全部测试
./scripts/run_tests.sh

# 按模块运行测试
./scripts/run_tests.sh --suite common
./scripts/run_tests.sh --suite master
./scripts/run_tests.sh --suite worker
./scripts/run_tests.sh --suite bellhop
./scripts/run_tests.sh --suite plugin

# 按层级运行测试
./scripts/run_tests.sh --suite unit
./scripts/run_tests.sh --suite integration
./scripts/run_tests.sh --suite system

# 生成 gtest XML 报告
./scripts/run_tests.sh --xml

# 打包发布
./scripts/build/package.sh distributed [debug|release]
./scripts/build/package.sh standalone [debug|release]
```

### 构建脚本维护
- `scripts/` 根目录下的构建脚本（`build.sh`, `run_tests.sh`）应随代码变更保持同步更新
- 当 CMakeLists.txt 或项目结构发生变化时，检查并更新相关脚本
- 脚本应保持简洁，支持常用构建场景的参数化配置
- `build.sh` 使用 Ninja 生成器，构建目录为 `build/<debug|release>/`
- `run_tests.sh` 支持按 suite/regex 过滤测试，支持 gtest XML 报告生成

### 架构约束

- **common 先构建**：`dcp_common` 为静态库，`master`/`worker`/`standalone` 均依赖它
- **Proto 统一编译**：所有 `.proto` 文件在 `src/common/proto/` 下由 `dcp_common` 统一编译
- **算法不直接链接**：`src/algorithm/` 通过独立插件进程接入，不在 `src/` 内直接链接
- **新增算法时**：在 `src/algorithm/CMakeLists.txt` 的 `DCP_ALGORITHM_REGISTRATION_SOURCES` 中添加注册源文件
- **插件包结构**：每个插件包包含 `plugin.yaml` + `bin/` 可执行文件，由 `PluginManifest` 解析
- **protoc 托管**：protoc 由 Conan 的 `protobuf::protoc` 提供（`$<TARGET_FILE:protobuf::protoc>`），protobuf 3.21.12 ≥ 3.15.0 无需 `--experimental_allow_proto3_optional`
- **GCC 13+ 兼容**：自动禁用 `-Werror` 以避免 protobuf 头文件告警
- **目标架构**：支持 x86_64 和 aarch64，由 `DCP_TARGET_ARCH` 变量控制

## 参考文档

- `docs/architecture.md`：系统架构、身份与路由、源码模块与调用链
- `docs/reference.md`：开发者指南、插件子系统、HTTP 接口、配置参考、部署指南与提交规范
- `conanfile.py`：Conan 2 依赖声明
