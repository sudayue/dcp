# DCP 框架集成指南

本文档说明如何将 BellhopLY 集成到 DCP 分布式计算平台。

## 1. 集成架构

```
┌─────────────────────────────────────────────────────────┐
│                     DCP Manager                          │
│  HTTP API: POST /api/v1/jobs/bellhop-tl                 │
│            GET /api/v1/jobs/{jobId}                     │
└───────────────────────┬─────────────────────────────────┘
                        │ brpc RPC (southbound)
                        ▼
┌─────────────────────────────────────────────────────────┐
│                     DCP Worker                           │
│  ┌─────────────────┐    ┌──────────────────────────┐   │
│  │ WorkerRuntime   │───▶│    BellhopAdapter        │   │
│  │ - Register      │    │ - RunTask()              │   │
│  │ - Heartbeat     │    │ - FromJson()             │   │
│  │ - PollTask      │    │ - RunBellhopAndLoadTl()  │   │
│  │ - ReportResult  │    │ - ExportResult()         │   │
│  └─────────────────┘    └────────────┬─────────────┘   │
│                                      │                  │
│                         ┌────────────▼─────────────┐   │
│                         │    bhc_interface         │   │
│                         │  (bellhop-ly-main)       │   │
│                         │ - from_json()            │   │
│                         │ - run()                  │   │
│                         │ - export_result()        │   │
│                         └──────────────────────────┘   │
└─────────────────────────────────────────────────────────┘
```

## 2. BellhopAdapter 适配器

DCP 通过 `BellhopAdapter` 类封装对 bellhop-ly-main 的调用。

### 2.1 类定义

```cpp
// dcp/src/worker/adapter/BellhopAdapter.h

namespace dcp {

// Bellhop 执行上下文
struct BellhopRunContext {
    std::string taskId;
    std::string payloadJson;
    std::string outputDir;
    std::string caseName;
    
    std::vector<std::string> bellhopConfigs;
    std::vector<double> bellhopFreqs;
    bool multiCase = false;
    
    // TL 结果存储
    std::vector<TlGrid> tlList;
    std::vector<double> tlSz, tlRz, tlRr, tlValues;
    int tlNs = 0, tlNz = 0, tlNr = 0;
};

// Bellhop 执行结果
struct BellhopRunResult {
    bool success;
    int errorCode;
    std::string message;
    std::string resultRef;
};

// Bellhop 适配器
class BellhopAdapter {
public:
    explicit BellhopAdapter(const std::string& defaultOutputDir = "./outputs");
    
    // 执行 Bellhop 计算任务
    BellhopRunResult RunTask(const std::string& taskId, const std::string& payloadJson) const;

private:
    bool FromJson(const std::string& taskId, const std::string& payloadJson,
                  BellhopRunContext* context, std::string* errorDetail) const;
    bool RunBellhopAndLoadTl(BellhopRunContext* context, std::string* errorDetail) const;
    void FromEnv(BellhopRunContext* context) const;
    BellhopRunResult ExportResult(const BellhopRunContext& context) const;
    
    std::string m_defaultOutputDir;
};

}  // namespace dcp
```

### 2.2 使用示例

```cpp
#include "adapter/BellhopAdapter.h"

int main() {
    // 创建适配器
    dcp::BellhopAdapter adapter("./outputs");
    
    // 执行任务
    std::string taskId = "task-123";
    std::string payloadJson = R"({
        "jobName": "test-job",
        "bellhop": {
            "NumThreads": 4,
            "freq": 100.0,
            ...
        }
    })";
    
    dcp::BellhopRunResult result = adapter.RunTask(taskId, payloadJson);
    
    if (result.success) {
        std::cout << "Task completed: " << result.resultRef << std::endl;
    } else {
        std::cerr << "Task failed: " << result.message << std::endl;
    }
    
    return 0;
}
```

## 3. 与 Worker 运行时的配合

### 3.1 WorkerRuntime 集成

```cpp
// dcp/src/worker/runtime/WorkerRuntime.cpp

bool WorkerRuntime::RunOnce() {
    // 1. 拉取任务
    PollTaskResponse pollResponse = m_schedulerApi->PollTask(pollRequest);
    
    if (pollResponse.tasks.empty()) {
        return false;
    }
    
    // 2. 执行任务
    for (const auto& task : pollResponse.tasks) {
        // 调用 BellhopAdapter 执行计算
        const BellhopRunResult runResult = m_bellhopAdapter.RunTask(
            task.taskId, task.payloadJson);
        
        // 3. 上报结果
        ReportTaskResultRequest reportRequest;
        reportRequest.taskId = task.taskId;
        reportRequest.success = runResult.success;
        reportRequest.errorCode = runResult.errorCode;
        reportRequest.resultRef = runResult.resultRef;
        reportRequest.message = runResult.message;
        
        m_schedulerApi->ReportTaskResult(reportRequest);
    }
    
    return true;
}
```

### 3.2 任务执行流程

```
Worker 启动
    │
    ▼
┌─────────────────┐
│ Register()      │ ◄─── 向 Manager 注册
└────────┬────────┘
         │
         ▼
┌─────────────────┐
│ SendHeartbeat() │ ◄─── 周期性心跳
└────────┬────────┘
         │
         ▼
┌─────────────────┐     无任务
│ RunOnce()       │ ─────────────► 等待后重试
└────────┬────────┘
         │ 有任务
         ▼
┌─────────────────┐
│ PollTask()      │ ◄─── 拉取待执行任务
└────────┬────────┘
         │
         ▼
┌─────────────────┐
│ BellhopAdapter  │ ◄─── 执行 Bellhop 计算
│ .RunTask()      │
└────────┬────────┘
         │
         ▼
┌─────────────────┐
│ ReportTaskResult│ ◄─── 上报执行结果
└────────┬────────┘
         │
         └──────► 循环执行 RunOnce()
```

## 4. 构建配置

### 4.1 作为 DCP 子模块构建

BellhopLY 作为 DCP 的子模块，通过 CMake 集成构建：

```cmake
# dcp/src/algorithm/CMakeLists.txt

# Bellhop algorithms integration for DCP

file(GLOB BELLHOPLY_SRC
    "${CMAKE_CURRENT_SOURCE_DIR}/bellhop-ly-main/src/algorithm/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/bellhop-ly-main/src/module/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/bellhop-ly-main/src/util/*.cpp"
)

add_library(bellhop_core SHARED ${BELLHOPLY_SRC})

# 公共头文件目录
target_include_directories(bellhop_core
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/bellhop-ly-main/include
        ${CMAKE_CURRENT_SOURCE_DIR}/bellhop-ly-main/src/algorithm
        ${CMAKE_CURRENT_SOURCE_DIR}/bellhop-ly-main/src/module
        ${CMAKE_CURRENT_SOURCE_DIR}/bellhop-ly-main/src/util
        ${CMAKE_CURRENT_SOURCE_DIR}/bellhop-ly-main/eigen
        ${DCP_THIRD_PARTY_INCLUDE}
)

target_compile_options(bellhop_core PRIVATE -Wno-error)
```

### 4.2 链接配置

```cmake
# dcp/src/worker/CMakeLists.txt

add_executable(dcp_worker
    WorkerApp.cpp
    WorkerApp.h
)

target_link_libraries(dcp_worker
    bellhop_core           # BellhopLY 核心库
    brpc                   # brpc 框架
    pthread
    # ... 其他依赖
)
```

### 4.3 独立构建

如需独立构建 BellhopLY：

```bash
cd dcp/src/algorithm/bellhop-ly-main
mkdir build && cd build
cmake ..
make
```

## 5. 输入输出处理

### 5.1 输入解析

BellhopAdapter 支持两种输入格式：

1. **JSON 格式**：直接从 payloadJson 解析
2. **ENV 格式**：从文件路径加载

```cpp
bool BellhopAdapter::FromJson(
    const std::string& taskId,
    const std::string& payloadJson,
    BellhopRunContext* context,
    std::string* errorDetail) const {
    
    // 解析 JSON，提取 bellhop 配置
    auto j = nlohmann::json::parse(payloadJson);
    
    // 支持单 case 和多 case
    if (j.contains("bellhop")) {
        // 单 case
        context->bellhopConfigs.push_back(j["bellhop"].dump());
    } else if (j.contains("bellhopCases")) {
        // 多 case
        context->multiCase = true;
        for (const auto& cfg : j["bellhopCases"]) {
            context->bellhopConfigs.push_back(cfg.dump());
        }
    }
    
    return true;
}
```

### 5.2 输出处理

```cpp
BellhopRunResult BellhopAdapter::ExportResult(
    const BellhopRunContext& context) const {
    
    BellhopRunResult result;
    result.success = true;
    
    // 生成结果文件路径
    std::string resultPath = context.outputDir + "/" + context.caseName + "_result.json";
    
    // 写入结果 JSON
    nlohmann::json resultJson;
    resultJson["caseName"] = context.caseName;
    resultJson["status"] = "SUCCESS";
    resultJson["tl"]["sz"] = context.tlSz;
    resultJson["tl"]["rz"] = context.tlRz;
    resultJson["tl"]["rr"] = context.tlRr;
    resultJson["tl"]["values"] = context.tlValues;
    
    std::ofstream(resultPath) << resultJson.dump(2);
    
    result.resultRef = resultPath;
    return result;
}
```

## 6. 错误处理

### 6.1 错误码定义

| 错误码 | 说明 |
|--------|------|
| 0 | 成功 |
| 1001 | JSON 解析失败 |
| 1002 | 参数校验失败 |
| 2001 | 强制失败（测试用） |
| 2002 | Bellhop 计算失败 |

### 6.2 错误处理示例

```cpp
BellhopRunResult BellhopAdapter::RunTask(
    const std::string& taskId,
    const std::string& payloadJson) const {
    
    BellhopRunContext context;
    std::string errorDetail;
    
    // 解析输入
    if (!FromJson(taskId, payloadJson, &context, &errorDetail)) {
        return {false, 1001, errorDetail, ""};
    }
    
    // 执行计算
    if (!RunBellhopAndLoadTl(&context, &errorDetail)) {
        return {false, 2002, errorDetail, ""};
    }
    
    return ExportResult(context);
}
```

## 7. 环境变量

| 变量名 | 说明 | 默认值 |
|--------|------|--------|
| `DCP_BELLHOP_OUTPUT_DIR` | 输出目录 | `./outputs` |

## 8. 相关文件

| 文件路径 | 说明 |
|----------|------|
| `dcp/src/worker/adapter/BellhopAdapter.h` | 适配器头文件 |
| `dcp/src/worker/adapter/BellhopAdapter.cpp` | 适配器实现 |
| `dcp/src/worker/runtime/WorkerRuntime.h` | Worker 运行时 |
| `dcp/src/worker/WorkerApp.h` | Worker 应用入口 |
| `dcp/src/algorithm/CMakeLists.txt` | 算法模块构建配置 |
