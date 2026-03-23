# DCP 开发者指南

本文档为 DCP 项目开发者提供代码规范、工作流程和开发指南。

---

## 1. 代码编写规范

### 1.1 适用范围
- 本规范适用于 `dcp/src/` 下所有 C/C++ 代码与相关脚本
- `dcp/third_party/` 和 `dcp/src/algorithm/bellhop-ly-main/` 保持上游命名，不做强制规范

### 1.2 行宽限制
- 每行代码最长 120 个字符
- 超过 120 时必须换行，优先在参数列表、链式调用、条件表达式处换行

### 1.3 命名规范

| 类型 | 规范 | 示例 |
|------|------|------|
| 函数名 | 大驼峰 (PascalCase) | `CalculateTransmissionLoss` |
| 类名 | 大驼峰 (PascalCase) | `TaskScheduler` |
| 结构体名 | 大驼峰 (PascalCase) | `TaskContext` |
| 变量名 | 小驼峰 (camelCase) | `taskId`, `workerCount` |
| class 成员 | m_ 前缀 | `m_name`, `m_taskQueue` |
| struct 成员 | 无前缀 | `taskId`, `status` |

### 1.4 源文件命名
- `*.h`, `*.hpp`, `*.cpp`, `*.cc` 文件名使用大驼峰
- 示例：`TaskScheduler.h`, `TaskScheduler.cpp`, `ErrorResponse.h`

### 1.5 代码示例

```cpp
class TaskScheduler {
public:
    bool SubmitTask(const TaskContext& taskContext);

private:
    std::string m_name;
    int m_workerCount;
};

struct TaskContext {
    std::string taskId;
    int priority;
};
```

### 1.6 注释规范
- 代码注释统一使用中文
- 文件头建议说明：文件职责、核心流程、上下游依赖
- 关键函数建议说明：输入、输出、边界行为、错误处理
- 注释与实现必须同步维护

---

## 2. Commit 提交规范

### 2.1 提交格式

```text
type(scope): subject

body（可选）

footer（可选）
```

### 2.2 type 定义

| type | 说明 |
|------|------|
| feat | 新功能 |
| fix | 缺陷修复 |
| refactor | 重构（不改行为） |
| perf | 性能优化 |
| docs | 文档变更 |
| test | 测试相关 |
| build | 构建系统或依赖变更 |
| chore | 杂项维护 |

### 2.3 提交示例

```text
feat(master): add HTTP endpoint for bellhop tl job submission

Add POST /api/v1/jobs/bellhop-tl and basic request validation.
Return jobId and accepted status for async scheduling.

Refs: #45
```

### 2.4 提交前检查清单
- 代码命名符合规范
- 无超过 120 字符的代码行
- 本地编译通过，测试通过
- Commit 信息符合格式

---

## 3. 开发工作流程

### 3.1 Phase 开发模式

项目采用 Phase 顺序开发模式：

```
Phase1 -> Phase2 -> Phase3 -> Phase4 -> Phase5 -> Phase6
```

| Phase | 目标 | 状态 |
|-------|------|------|
| Phase1 | 工程与协议基线 | 已完成 |
| Phase2 | 最小可用闭环 | 已完成 |
| Phase3 | 调度与容错 | 已完成 |
| Phase4 | 持久化与恢复 | 已完成 |
| Phase5 | 多节点稳定与可观测 | 已完成 |
| Phase6 | 性能优化与发布 | 已完成 |

### 3.2 状态流转

```
TODO -> IN_PROGRESS -> BLOCKED -> REVIEW -> DONE
```

### 3.3 强制规则

- 功能开发与单元测试同步提交
- 禁止"功能先上、测试后补"
- 缺陷修复必须补回归测试

---

## 4. 测试规范

### 4.1 测试目录结构

```
dcp/test/
├── common/           # 公共模块测试
│   └── unit/
├── master/          # Master 测试
│   ├── unit/
│   ├── integration/
│   └── system/
├── worker/           # Worker 测试
│   ├── unit/
│   └── integration/
└── algorithm/        # 算法测试
    └── bellhop/
```

### 4.2 运行测试

```bash
# 运行所有测试
./bin/run_tests.sh debug

# 使用 ctest 运行
cd build/debug && ctest --output-on-failure

# HTTP 冒烟测试
./bin/http_smoke.sh debug
```

---

## 5. 项目结构

```
dcp/
├── src/
│   ├── master/          # Master 服务
│   │   ├── runtime/     # JobRuntime（统一管理Job/Worker状态）
│   │   ├── service/     # MasterServiceImpl（统一HTTP+RPC服务）
│   │   └── proto/       # HTTP 服务 proto 定义
│   ├── worker/           # Worker 服务
│   │   ├── runtime/     # WorkerSchedulerClient
│   │   ├── service/     # WorkerServiceImpl
│   │   └── WorkerApp.h/cpp  # 应用入口
│   ├── common/           # 公共模块
│   │   ├── proto/       # Protobuf 定义（scheduler.proto）
│   │   ├── model/       # 数据模型（JobModel）
│   │   ├── plugin/      # 插件系统（DcpPluginApi.h, PluginLoader）
│   │   └── cleanup/     # 结果清理（ResultCleanup）
│   └── algorithm/        # Bellhop 算法
│       └── bellhop-ly-main/
├── plugins/              # 算法插件目录
│   └── bellhop/          # Bellhop 插件实现
├── test/                 # 测试代码
├── docs/                 # 文档
├── bin/                  # 构建脚本
├── config/               # 配置文件
├── scripts/              # 工具脚本
│   ├── deploy/           # 集群部署
│   └── release/          # 发布打包
└── third_party/          # 三方依赖
```

---

## 6. 插件开发指南

### 6.1 插件接口

第三方算法插件需实现 `DcpPluginApi.h` 中定义的 C ABI 接口：

```cpp
// DcpPluginApi.h
#define DCP_PLUGIN_API_VERSION 1

// 必须实现
DCP_PLUGIN_EXPORT int dcp_plugin_api_version();        // 返回 API 版本
DCP_PLUGIN_EXPORT const char* dcp_plugin_name();        // 返回算法名称
DCP_PLUGIN_EXPORT int dcp_plugin_compute(               // 执行计算
    const char* inputJson, int inputJsonLen,
    char** outputJson, int* outputJsonLen);
DCP_PLUGIN_EXPORT void dcp_plugin_free(char* ptr);      // 释放内存

// 可选实现
DCP_PLUGIN_EXPORT const char* dcp_plugin_description();      // 算法描述
DCP_PLUGIN_EXPORT const char* dcp_plugin_result_extension(); // 结果文件扩展名
```

### 6.2 插件开发示例

```cpp
#include "DcpPluginApi.h"
#include <cstdlib>
#include <cstring>

DCP_PLUGIN_EXPORT int dcp_plugin_api_version() {
    return DCP_PLUGIN_API_VERSION;
}

DCP_PLUGIN_EXPORT const char* dcp_plugin_name() {
    return "my-algorithm";
}

DCP_PLUGIN_EXPORT int dcp_plugin_compute(
    const char* inputJson, int inputJsonLen,
    char** outputJson, int* outputJsonLen) {
    
    // 1. 解析输入 JSON
    // 2. 执行算法计算
    // 3. 生成输出 JSON
    
    std::string result = R"({"status": "success", "data": [...]})";
    
    *outputJson = (char*)malloc(result.size() + 1);
    memcpy(*outputJson, result.c_str(), result.size() + 1);
    *outputJsonLen = (int)result.size();
    
    return 0;  // 0 表示成功
}

DCP_PLUGIN_EXPORT void dcp_plugin_free(char* ptr) {
    free(ptr);
}
```

### 6.3 插件编译

```cmake
# CMakeLists.txt
add_library(my_plugin SHARED MyPlugin.cpp)
target_include_directories(my_plugin PRIVATE ${DCP_PLUGIN_SDK}/include)
set_target_properties(my_plugin PROPERTIES
    PREFIX "lib"
    OUTPUT_NAME "my_plugin"
    CXX_VISIBILITY_PRESET hidden
)
```

### 6.4 插件部署

```bash
# 将编译好的 .so 文件放入 Worker 的 plugin_dir 目录
cp libmy_plugin.so /path/to/worker/plugins/

# Worker 启动时自动加载
./dcp_worker --plugin_dir=/path/to/worker/plugins
```

---

## 7. 构建指南

```bash
# Debug 构建
./bin/build.sh debug

# Release 构建
./bin/build.sh release

# 清理构建
./bin/build.sh clean

# 运行测试
cd build/debug && ctest --output-on-failure
```

---

## 参考资料

- [系统架构设计](architecture.md)
- [用户使用指南](user-guide.md)
- [插件架构设计](plugin-architecture.md)
- [开发历史归档](history/development-history.md)
