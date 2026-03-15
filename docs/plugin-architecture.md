# DCP 算法插件化架构设计文档

## 1. 背景与目标

当前 DCP 框架将 Bellhop 算法硬编码在 Worker 中（`BellhopAdapter` 作为 `WorkerApp` 的成员变量），
导致新增算法必须修改框架代码。随着后续需要接入多个第三方团队提供的声学算法库（以动态库 + 头文件形式交付），
需要将框架重构为插件化架构，实现算法与框架的彻底解耦。

### 1.1 设计目标

- 框架不解析任何算法参数（输入 JSON 透传）
- 框架不感知输出结构（结果 JSON 透传，合并由插件实现）
- 分片由用户通过 `shardBy` 字段声明，框架做通用拆分；分片和合并均为可选
- 插件通过纯 C ABI 接口交互，无 C++ ABI 风险
- 插件在进程启动时一次性加载（dlopen），非任务运行时加载
- 代码支持多算法（PluginLoader 加载目录下所有 .so），部署推荐单 Worker 单算法（进程隔离）
- Master 按算法名维护独立 Channel，精确路由到支持目标算法的 Worker

### 1.2 约束条件

- 算法由第三方团队提供动态库（.so）和头文件
- 不同算法的输入参数完全不同，无法统一
- 输出格式由 DCP 定义 Schema 文档，插件按规范返回
- 运行时热插拔不是必须，进程重启即可生效

---

## 2. 目标架构

```
+-----------+                    +----------------------------+
|  Client   | --HTTP+JSON------> |         Master             |
+-----------+                    |  - GenericShardProcessor    |
                                 |  - 按算法名路由 Channel     |
                                 |  - PluginLoader (merge)     |
                                 +--------+---+---+------------+
                                          |   |   |
                          按算法选 Channel  |   |   |
                         +----------------+   |   +----------------+
                         |                    |                    |
                         v                    v                    v
                  +-----------+        +-----------+        +-----------+
                  | Worker    |        | Worker    |        | Worker    |
                  | bellhop   |        | kraken    |        | future    |
                  +-----------+        +-----------+        +-----------+
                  | PluginLoader       | PluginLoader       | PluginLoader
                  |  └ bellhop.so      |  └ kraken.so       |  └ future.so
                  +-----------+        +-----------+        +-----------+
```

### 2.1 数据流

```
用户请求 JSON（含 algorithm、可选 shardBy）
    |
    v
Master: GenericShardProcessor 按 shardBy 声明拆分
    |  每个分片的 payloadJson = 子 JSON 字符串
    v
Master: GetChannelForAlgorithm(algorithm) 选路由
    |
    v
Worker: PluginLoader.Compute(algorithm, payloadJson) → dcp_plugin_compute
    |  插件内部：解析自己的输入 → 调用算法库 → 按 Schema 组装输出
    v
Worker: 返回 outputJson 字符串 → Master
    |
    v
Master: 所有分片完成后 → PluginLoader.Merge(algorithm, shardResults)
    |  若插件未实现 merge → 框架包装为数组返回
    v
Master: 返回结果给用户
```

---

## 3. 部署模型

**代码层面一律支持多算法**，**部署层面推荐单 Worker 单算法（进程隔离）**。

```
# 推荐部署方式：每个 Worker 实例的 plugins/ 下只放一个 .so
worker-bellhop-01/plugins/libbellhop_plugin.so   # 监听 :8720
worker-bellhop-02/plugins/libbellhop_plugin.so   # 监听 :8721
worker-kraken-01/plugins/libkraken_plugin.so     # 监听 :8730

# 简单场景可合并部署（只需多放 .so，代码零修改）
worker-all/plugins/libbellhop_plugin.so
worker-all/plugins/libkraken_plugin.so
```

进程隔离的价值：第三方算法质量不可控，一个算法崩溃/泄漏不影响其他算法的 Worker。

---

## 4. 插件 C ABI 接口

文件：`src/common/plugin/DcpPluginApi.h`

### 4.1 必须实现

| 函数 | 说明 |
|------|------|
| `dcp_plugin_api_version()` | 返回 API 版本号，框架启动时校验 |
| `dcp_plugin_name()` | 返回算法名称（如 `"bellhop-tl"`），作为注册 key |
| `dcp_plugin_compute(inputJson, inputJsonLen, &outputJson, &outputJsonLen)` | 核心计算：接收 JSON 字符串，返回 JSON 字符串 |
| `dcp_plugin_free(ptr)` | 释放插件内部 malloc 的内存 |

### 4.2 可选实现

| 函数 | 说明 |
|------|------|
| `dcp_plugin_merge(shardResults, shardCount, &mergedJson, &mergedJsonLen)` | 多分片结果合并 |
| `dcp_plugin_description()` | 算法描述（用于日志/管理界面） |

### 4.3 接口定义

```c
#ifndef DCP_PLUGIN_API_H
#define DCP_PLUGIN_API_H

#define DCP_PLUGIN_API_VERSION 1
#define DCP_PLUGIN_EXPORT extern "C" __attribute__((visibility("default")))

DCP_PLUGIN_EXPORT int         dcp_plugin_api_version();
DCP_PLUGIN_EXPORT const char* dcp_plugin_name();
DCP_PLUGIN_EXPORT int  dcp_plugin_compute(
    const char* inputJson, int inputJsonLen,
    char** outputJson,     int* outputJsonLen);
DCP_PLUGIN_EXPORT void dcp_plugin_free(char* ptr);

DCP_PLUGIN_EXPORT int  dcp_plugin_merge(
    const char** shardResults, int shardCount,
    char** mergedJson,         int* mergedJsonLen);
DCP_PLUGIN_EXPORT const char* dcp_plugin_description();

#endif
```

### 4.4 第三方开发示例

```cpp
#include "DcpPluginApi.h"
#include "my_algorithm_lib.h"
#include <cstdlib>
#include <cstring>

DCP_PLUGIN_EXPORT int         dcp_plugin_api_version() { return DCP_PLUGIN_API_VERSION; }
DCP_PLUGIN_EXPORT const char* dcp_plugin_name()        { return "my-algo"; }

DCP_PLUGIN_EXPORT int dcp_plugin_compute(
    const char* inputJson, int inputJsonLen,
    char** outputJson, int* outputJsonLen) {
    // 1. 按自己的方式解析输入
    // 2. 调用自己的算法库计算
    // 3. 按 DCP 输出 Schema 组装结果 JSON
    // 4. malloc 并返回
    std::string result = /* ... */;
    *outputJson = (char*)malloc(result.size() + 1);
    memcpy(*outputJson, result.c_str(), result.size() + 1);
    *outputJsonLen = (int)result.size();
    return 0;
}

DCP_PLUGIN_EXPORT void dcp_plugin_free(char* ptr) { free(ptr); }
```

---

## 5. PluginLoader

文件：`src/common/plugin/PluginLoader.h/.cpp`

放在 `src/common/` 而非 `src/worker/`，因为 Master 和 Worker 都需要使用
（Master 需调用 merge 函数）。

### 5.1 核心职责

1. 扫描 `pluginDir` 下所有 `.so` 文件
2. `dlopen` 加载，`dlsym` 获取函数指针
3. 校验 `dcp_plugin_api_version()` 返回值，版本不匹配则 `dlclose` 并跳过
4. 按 `dcp_plugin_name()` 注册到内部 map
5. 析构时 `dlclose`

### 5.2 加载时机

**在 `WorkerApp::Start()` 中，注册 Worker 之前一次性加载**。
插件必须在注册前加载完成，因为注册时需上报算法列表。

```
WorkerApp::Start() {
    1. 幂等检查
    2. PluginLoader.LoadFromDirectory(pluginDir)   ← 进程启动时
    3. 建立到 Master 的 RPC 连接
    4. RegisterWorker(pluginLoader.ListAlgorithms())
    5. 启动 RPC Server
}
```

### 5.3 接口

```cpp
class PluginLoader {
public:
    bool LoadFromDirectory(const std::string& pluginDir);
    bool HasPlugin(const std::string& name) const;
    int  Compute(const std::string& name,
                 const std::string& inputJson,
                 std::string& outputJson) const;
    bool Merge(const std::string& name,
               const std::vector<std::string>& shardResults,
               std::string& mergedJson) const;
    std::vector<std::string> ListAlgorithms() const;
    ~PluginLoader();
};
```

---

## 6. 通用分片机制

文件：`src/master/policy/GenericShardProcessor.h/.cpp`

### 6.1 设计原则

- 用户在 JSON 中通过 `shardBy` 字段声明需要拆分的字段名
- 框架不感知字段的语义（不知道是频率还是深度），只做通用的"数组拆单值"
- 无 `shardBy` 或 `shardBy` 为空时不分片，整个 JSON 作为单任务

### 6.2 使用示例

```json
{
    "algorithm": "bellhop-tl",
    "shardBy": ["freq", "src_depth"],
    "freq": [100, 200, 500],
    "src_depth": [10, 50],
    "range": 100,
    "src_lon": 115.988
}
```

生成 3 x 2 = 6 个分片，每个分片中 `freq` 和 `src_depth` 变为单值，
`shardBy` 字段被移除。

### 6.3 算法

1. 读取 `inputConfig["shardBy"]` 数组
2. 对每个字段名，检查对应值是否为数组且 `size > 1`
3. 笛卡尔积展开
4. 从每个分片配置中删除 `shardBy` 字段

---

## 7. Master 按算法路由

### 7.1 问题

当前所有 Worker 共用一个 `brpc::Channel`（`file://config/workers.list`），
任务可能被分发到不支持该算法的 Worker。

### 7.2 方案

按算法名维护独立 Channel，每个算法一个 list 文件：

```
config/
├── workers.list                  # 保留为兜底（向后兼容）
├── workers.bellhop-tl.list       # 支持 bellhop 的 Worker 列表
└── workers.kraken-nm.list        # 支持 kraken 的 Worker 列表
```

### 7.3 Channel 管理

```cpp
// MasterServiceImpl 成员
std::unique_ptr<brpc::Channel> m_defaultChannel;  // 旧 workers.list 兜底
std::unordered_map<std::string, std::unique_ptr<brpc::Channel>> m_algorithmChannels;
```

- `EnsureAlgorithmChannel(algorithm)` — Worker 注册时按需创建
- `GetChannelForAlgorithm(algorithm)` — 分发时选择，fallback 到 `m_defaultChannel`

### 7.4 Worker 注册流程

1. Worker 启动 → `PluginLoader.LoadFromDirectory()` 加载 `.so`
2. Worker 向 Master 发送 `RegisterWorker`，上报 `supported_algorithms`
3. Master 收到注册请求：
   - 保存 `m_workerAlgorithms[endpoint] = algorithms`
   - 按算法写入 `config/workers.{algorithm}.list`
   - `EnsureAlgorithmChannel(algorithm)` 创建对应 Channel
   - brpc `file://` 命名服务自动监控文件变化，Channel 后端列表实时更新

### 7.5 文件命名约定

```cpp
std::string GetAlgorithmListPath(const std::string& algorithm) const {
    std::filesystem::path dir(m_workerListPath).parent_path();
    return (dir / ("workers." + algorithm + ".list")).string();
}
```

---

## 8. 插件驱动的结果合并

### 8.1 合并场景

| 用户请求 | 框架行为 | 调用的插件函数 |
|---------|---------|-------------|
| 不带 `shardBy` | 不分片，单任务直发 | `compute` |
| 带 `shardBy` + 插件有 `merge` | 分片 → 并行计算 → 插件合并 | `compute` + `merge` |
| 带 `shardBy` + 插件无 `merge` | 分片 → 并行计算 → 框架包装为数组返回 | `compute` |

### 8.2 框架侧处理

`JobRuntime::AggregateResults` 改为：

1. 尝试调用 `m_pluginLoader->Merge(job.algorithm, shardResults, mergedJson)`
2. 如果插件提供了 `merge`，直接写入 `result.json`
3. 如果插件没有 `merge`，将所有分片结果包装为 JSON 数组返回

---

## 9. Bellhop 迁移

### 9.1 当前状态

```
src/algorithm/bellhop-ly-main/  →  源码编译为 bellhop_core.so
src/worker/adapter/BellhopAdapter.cpp  →  编译进 dcp_worker_core.a
```

### 9.2 目标状态

**Bellhop 算法库改为 third_party 格式：**

```
third_party/bellhop/
├── include/
│   ├── bhc_interface.h
│   ├── bhc_params.h
│   └── ThreadPool.h
└── lib/
    ├── x86_64/
    │   └── libbellhop_1.0.0.so
    └── aarch64/
        └── libbellhop_1.0.0.so
```

**BellhopAdapter 改为独立插件 .so：**

```
plugins/bellhop/
├── BellhopPlugin.cpp       # 封装 BellhopAdapter 逻辑，导出 C API
└── CMakeLists.txt           # 编译为 libbellhop_plugin.so，链接 bellhop_core
```

---

## 10. ABI 稳定性控制

### 10.1 版本校验

```c
DCP_PLUGIN_EXPORT int dcp_plugin_api_version() { return DCP_PLUGIN_API_VERSION; }
```

框架加载时检查版本号，不匹配则拒绝加载。

### 10.2 接口冻结规则

- `DcpPluginApi.h` 中的函数签名一旦发布，只能新增函数，不能修改或删除已有函数
- API 版本号在不兼容变更时递增

### 10.3 第三方 SDK 包

```
dcp-plugin-sdk/
├── include/
│   └── DcpPluginApi.h            # 插件 C 接口定义
├── schema/
│   └── output_schema.json        # 输出 JSON Schema 文档
├── examples/
│   └── example_plugin.cpp        # 示例插件实现
└── README.md                     # 开发指南
```

---

## 11. 文件变更汇总

### 新增文件

| 文件 | 说明 |
|------|------|
| `src/common/plugin/DcpPluginApi.h` | 插件 C ABI 接口定义 |
| `src/common/plugin/PluginLoader.h` | 插件加载器头文件（Master/Worker 共用） |
| `src/common/plugin/PluginLoader.cpp` | 插件加载器实现 |
| `src/master/policy/GenericShardProcessor.h` | 通用分片处理器头文件 |
| `src/master/policy/GenericShardProcessor.cpp` | 通用分片处理器实现 |
| `plugins/bellhop/BellhopPlugin.cpp` | Bellhop 插件实现 |
| `plugins/bellhop/CMakeLists.txt` | Bellhop 插件构建 |
| `docs/plugin-architecture.md` | 本设计文档 |

### 修改文件

| 文件 | 变更内容 |
|------|---------|
| `src/worker/WorkerApp.h` | 删除 BellhopAdapter/AlgorithmRegistry 成员，新增 PluginLoader |
| `src/worker/WorkerApp.cpp` | Start() 中注册前加载插件，删除硬编码注册 |
| `src/worker/WorkerMain.cpp` | 新增 --plugin_dir GFlag |
| `src/worker/service/WorkerServiceImpl.h` | 构造参数改为 PluginLoader* |
| `src/worker/service/WorkerServiceImpl.cpp` | ExecuteTask 改为调用 PluginLoader::Compute |
| `src/worker/CMakeLists.txt` | 删除 adapter 文件和 bellhop_core 链接 |
| `src/common/CMakeLists.txt` | 新增 PluginLoader.cpp 和 -ldl |
| `src/master/service/MasterServiceImpl.h` | m_channel 改为 m_defaultChannel + m_algorithmChannels |
| `src/master/service/MasterServiceImpl.cpp` | 分片替换为 GenericShardProcessor；按算法选 Channel |
| `src/master/runtime/JobRuntime.h` | JobRecord 增加 algorithm；新增 PluginLoader* 和 GetAlgorithmListPath |
| `src/master/runtime/JobRuntime.cpp` | AggregateResults 调用插件 merge；AddWorkerToFile 按算法分文件 |
| `src/master/MasterApp.h/.cpp` | 新增 PluginLoader + pluginDir |
| `src/algorithm/CMakeLists.txt` | 源码编译改为 imported target |

### 删除文件

| 文件 | 原因 |
|------|------|
| `src/worker/adapter/AlgorithmAdapter.h` | 被 DcpPluginApi.h 替代 |
| `src/worker/adapter/AlgorithmRegistry.h/.cpp` | 被 PluginLoader 替代 |
| `src/worker/adapter/BellhopAdapter.h/.cpp` | 移入 plugins/bellhop/ |
| `src/master/policy/ShardPolicy.h/.cpp` | 被 GenericShardProcessor 替代 |

---

## 12. 实施阶段

```
阶段 0: 设计文档（本文档）
    |
    v
阶段 1: DcpPluginApi.h + PluginLoader
    |         \
    v          v
阶段 2       阶段 5
WorkerApp     Bellhop 插件 .so
解耦           |
  |   \        v
  v    v    阶段 6
阶段3  阶段4  bellhop_core 转 third_party
通用   合并+     |
分片   算法路由   |
  |    |        |
  v    v        v
    阶段 7: 清理废弃代码
```

阶段 1/2/5 可并行推进，阶段 3/4 依赖阶段 2 完成，阶段 7 最后收尾。
