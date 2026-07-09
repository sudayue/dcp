# ModelManager 重构设计方案

> **实施进度**：Phase 1 ✅｜Phase 2 ⚠️ 偏离原设计｜Phase 3 ✅（gRPC 构建选项仍 TODO）｜Phase 4 ✅｜Phase 5 ✅｜Phase 6 ✅。详见第 12 节。

## 1. 问题陈述

当前模型加载（ZIP 插件）的功能拆分在两个位置，边界不合理：

| 位置 | 职责 |
|---|---|
| `plugins/model_loader/` (`libdcp_model_loader.so`) | IPlugin 实现、model_info.json 解析、SHA256、catalog 匹配、dlopen 算法 .so、环境注入、DylibLoader |
| `src/plugin/host/` (`dcp_plugin_host`) | CLI 入口、brpc Server、自注册 Worker、plugin.yaml 解析、dlopen IPlugin .so |

核心痛点：

1. **无法独立使用/调试** — model_loader 没有自己的 `main()`，必须由 `dcp_plugin_host` 拉起，调试算法 .so 需要起完整 host + worker 链路
2. **职责分裂** — ZIP 插件的完整功能分在"可插拔插件"和"框架宿主"两处，逻辑纠缠
3. **协议绑定** — 当前强绑 brpc，无法接入 Java/Go/Python 等异构系统
4. **多算法包隔离** — 不同算法包的 .so 可能有依赖冲突（如不同 Python 版本），需要进程隔离

## 2. 目标

新建 **`dcp_model_manager`**——ZIP 算法包（函数指针 + JSON in/out）专属宿主进程，具备：

- 可独立启动、独立调试、独立执行
- 可脱离 DCP 框架独立使用，也可接入 DCP 框架利用分布式调度
- 可通过构建参数选择 brpc 或 gRPC 作为 RPC 协议
- 一个进程管一个算法包，多实例由运维编排负责启停

## 3. 核心设计决策摘要

| # | 决策 | 结论 |
|---|---|---|
| 3.1 | 算法包注册方式 | 显式指定 `--model-dir`，不扫描目录 |
| 3.2 | 进程模型 | 一个进程 = 一个算法包，多实例由运维编排（systemd/k8s）启停 |
| 3.3 | 配置文件 | 不读 dcp.yaml，所有配置来自 CLI 参数 |
| 3.4 | catalog 文件 | 外部文件，通过 `--catalog` 参数传入 |
| 3.5 | 插件类型边界 | ModelManager 只管 ZIP 算法包（函数指针 + JSON in/out）；源码构建插件（IPlugin）仍由 dcp_plugin_host 服务 |
| 3.6 | loader 加载方式 | ModelLoader 为 C++ 类，**直接编入 dcp_model_manager**（静态链接，无独立 .so）；唯一 dlopen 是内部加载第三方预编译算法 .so（RTLD_NOW\|RTLD_LOCAL） |
| 3.7 | loader 接口 | C++ 类 API（`Load()` 工厂 + Get* 访问器 + `Execute()`），无 C ABI、无跨 .so dlsym |
| 3.8 | loader 依赖 | 随 dcp_model_manager 编入，复用可执行文件依赖（nlohmann_json + OpenSSL::Crypto + dl） |
| 3.9 | RPC 协议 | 构建时选择 brpc / gRPC，同一套 `.proto` 文件，不同产物 |
| 3.10 | HTTP 支持 | HTTP 为 proto service 的 JSON 转码 |
| 3.11 | CLI 模式 | gflags 驱动，多模式通过 flag 组合切换 |
| 3.12 | 插件元数据 | Worker 侧 SQLite 存储（RegisterModel 时写入），Master 查 WorkerService::GetPluginsInfo |
| 3.13 | Worker 与 ModelManager 关系 | Worker 单向依赖 ModelManager（仅接收 RegisterModel RPC），Worker 不反向依赖 ModelManager |
| 3.14 | Master 数据源 | `ListModels` 走 `GetPluginsInfo`（全量元数据，单 Worker 即完整集）；`ListAlgorithms` 分布式走 `WorkerRegistry` push 聚合（`UpdateWorkerAlgorithms` 上报，多 Worker `worker_count` 计数），standalone 走 executor `ListAlgorithms`（IsLocalMode 显式分支） |
| 3.15 | Standalone | ModelManager 以库链接，同进程共享 brpc Server |
| 3.16 | 目录重命名 | `src/plugin/` → `src/plugins/`，全局 include 路径同步更新 |

## 4. 最终架构

### 4.1 两类插件 = 两类宿主

```
ZIP 算法包                         源码构建插件
(model_info.json)                  (plugin.yaml + IPlugin .so)
       │                                  │
       ▼                                  ▼
dcp_model_manager                  dcp_plugin_host (保留)
  ModelLoader (编入 C++ 类)          dlopen IPlugin .so
    内部 dlopen 算法 .so             -> IPlugin*
    → 函数指针                       → PluginHostService → brpc
  brpc/gRPC Service (直实现)              │
       │                                  │
       └────────────┬─────────────────────┘
                    │ RegisterModel RPC (同一 proto)
                    ▼
                 Worker
              PluginRegistry (路由表 + catalog id 索引)
              SQLite (插件元数据)
```

**`dcp_model_manager`**：只管理函数指针模型，不接触 IPlugin。brpc Service 直接内联实现（Handshake / Execute / HealthCheck），不经过 PluginHostService 桥接。

**`dcp_plugin_host`**（保留）：管理 IPlugin 模型（bellhop、demo_model 等），保留 PluginHostService 桥接。

### 4.2 模块总览

```
src/plugins/
├── ModelManager/                          # dcp_model_manager 可执行文件
│   ├── CMakeLists.txt
│   ├── ModelManagerMain.cpp               # CLI 入口：gflags 解析 + 模式分发
│   ├── ModelManagerService.cpp/h          # brpc PluginRuntimeService 直实现
│   ├── RegistrationHelper.cpp/h           # Worker 自注册逻辑
│   │
│   └── Loader/                            # ModelLoader C++ 类（编入 dcp_model_manager，无独立 .so）
│       ├── ModelLoader.h                  # ModelLoader 类声明（Load 工厂 + Get* + Execute）
│       └── ModelLoader.cpp                # model_info.json + catalog + SHA256 + dlopen 算法 .so + env + dlsym
│
├── Host/                                  # dcp_plugin_host 保留
│   ├── CMakeLists.txt
│   ├── PluginHostMain.cpp                 # 入口
│   ├── PluginHostService.cpp/h            # IPlugin → brpc 桥接
│   └── PluginManifestLoader.cpp/h         # plugin.yaml 解析
│
├── IPlugin.h                              # 插件统一接口
└── PluginConstants.h                      # 错误码 + 超时常量
```

### 4.3 进程架构

```
                         ┌──────────────────────┐
                         │      Master          │
                         │  (HTTP + brpc)       │
                         └──────┬───────────────┘
                                │ ExecuteJob / GetPluginsInfo
                                │
              ┌─────────────────┼─────────────────────┐
              │                 │                     │
     ┌────────▼────────┐  ┌────▼──────────┐  ┌───────▼─────────┐
     │   Worker 1      │  │  Worker 2     │  │   Worker N      │
     │  brpc Server    │  │               │  │                 │
     │  PluginRegistry │  │  ...          │  │  ...            │
     │  PluginRegService│  │              │  │                 │
     │  SQLite          │  │              │  │                 │
     └───┬──────┬───────┘  └──────────────┘  └─────────────────┘
         │      │
         │      │ RegisterModel RPC
         │      │
    ┌────▼──┐ ┌─▼──────────┐  ┌──────────────┐
    │ MM #1 │ │ MM #2      │  │plugin_host#1 │
    │algo A │ │ algo B     │  │  bellhop     │
    └───────┘ └────────────┘  └──────────────┘
   每个进程 = 一个算法包 + 独立 RPC 端口
   运维编排启停
```

### 4.4 ModelManager 内部流程

```
main()
  ├─ gflags 解析 (--model-dir, --rpc, --register-to, --http, --input, --catalog)
  ├─ ModelLoader::Load(modelDir, catalogPath)   // 静态工厂，失败返回 nullptr
  │   ├─ 解析 model_info.json
  │   ├─ SHA256 -> pluginId
  │   ├─ 匹配 catalog JSON -> catalogId
  │   ├─ dlopen 算法 .so (RTLD_NOW | RTLD_LOCAL)
  │   ├─ 环境注入 (source env.sh -> setenv)
  │   └─ dlsym calc_function_name -> 函数指针
  │   -> 返回 unique_ptr<ModelLoader>，成员持有 handle / 元数据
  │
  ├─ [有 --rpc / --register-to]
  │   ├─ 创建 ModelManagerService(handle) → 注册到 brpc/gRPC Server
  │   ├─ StartServer → bind 端口
  │   └─ [有 --register-to] → RegisterModel RPC → Worker
  │
  ├─ [有 --http]
  │   └─ HTTP = proto service JSON 转码
  │
  ├─ [有 --input]
  │   └─ loader->Execute(input) → stdout → process exit
  │
  └─ [无 --input]
      └─ Server 阻塞服务
```

### 4.5 CLI 使用示例

```bash
# 独立执行（一次性计算，输出到 stdout）——调试的最简路径
dcp_model_manager --model-dir ./my_model/ --input '{"freq":100}'

# 起 brpc 服务（自动分配端口，自注册到 Worker）
dcp_model_manager --model-dir ./my_model/ --rpc :0 --register-to 127.0.0.1:8721

# 起 gRPC 服务（构建时选了 gRPC 的产物）
dcp_model_manager --model-dir ./my_model/ --rpc :0 --register-to 127.0.0.1:8721

# 起 HTTP 服务（独立使用，不注册 Worker）
dcp_model_manager --model-dir ./my_model/ --http :8080

# 指定 catalog 文件
dcp_model_manager --model-dir ./my_model/ --catalog ./PROPOGATION.json \
  --rpc :8721 --register-to 127.0.0.1:8721

# 调试
gdb --args dcp_model_manager --model-dir ./my_model/ --input '{"freq":100}'
```

### 4.6 算法包目录结构

```
# ZIP 类型（ModelManager 处理）
my_model/
├── model_info.json          # 必填
├── lib/libalgo.so           # dynamic_link_lib_name
└── env.sh                   # 可选，dlopen 前 source 注入环境变量

# 源码构建类型（dcp_plugin_host 处理，不变）
bellhop/
├── plugin.yaml              # 必填
└── lib/libdcp_plugin_bellhop.so  # IPlugin 实现
```

## 5. ModelLoader（C++ 类，编入 dcp_model_manager）

> **方案变更（Phase 2 偏离原设计）**：原设计为独立 `libdcp_model_loader.so` + 纯 C ABI（4 函数）+ dlsym。
> 实际将 `ModelLoader` 作为 C++ 类直接编译进 `dcp_model_manager` 可执行文件（`src/plugins/ModelManager/Loader/`），
> 无独立 .so、无 C ABI、无跨 .so dlsym。唯一保留的 dlopen 是 `Load()` 内部加载第三方预编译算法 .so（`RTLD_NOW | RTLD_LOCAL`）。

### 5.1 类接口

```cpp
class ModelLoader {
public:
    // 全自动加载：解析 model_info.json + catalog -> SHA256 -> 匹配 catalog ->
    //            dlopen 算法 .so -> env 注入 -> dlsym。失败返回 nullptr
    static std::unique_ptr<ModelLoader> Load(const std::string& modelDir,
                                             const std::string& catalogPath = "");
    ~ModelLoader();  // dlclose 算法 .so，释放内部资源

    ModelLoader(const ModelLoader&) = delete;
    ModelLoader& operator=(const ModelLoader&) = delete;

    const std::string& GetPluginId() const;       // SHA256(model_info.json)[:12]
    const std::string& GetVersion() const;        // model_info.json version
    const std::string& GetModelInfoJson() const;  // model_info.json 原文（归一化 JSON）
    int GetCatalogId() const;                     // 匹配到的 catalog id，-1 无
    const std::vector<std::string>& GetAlgorithms() const;  // 算法名列表

    int Execute(const std::string& inputJson, std::string& outputJson);  // 0 成功，非 0 失败
};
```

### 5.2 依赖

随 `dcp_model_manager` 编入，复用可执行文件依赖：

| 库 | 用途 |
|---|---|
| `nlohmann_json` | model_info.json / catalog JSON 解析 |
| `OpenSSL::Crypto` | SHA256 |
| `dl` | dlopen / dlsym / dlclose（加载第三方算法 .so） |

### 5.3 不依赖

- brpc / protobuf（ModelLoader 不接触 RPC，由 `ModelManagerService` 桥接）
- yaml-cpp
- dcp::plugin_sdk（IPlugin.h）-- ModelManager 只管函数指针模型，不接触 IPlugin

## 6. Proto 变更

### 6.1 `scheduler.proto`

`WorkerService` 新增 RPC（Worker 从 SQLite 直接返回插件信息）：

```protobuf
service WorkerService {
    rpc ExecuteJob(ExecuteJobRequest) returns (ExecuteJobResponse);
    rpc HealthCheck(WorkerHealthCheckRequest) returns (WorkerHealthCheckResponse);
    rpc GetPluginsInfo(GetPluginsInfoRequest) returns (GetPluginsInfoResponse);  // 新增
}

message GetPluginsInfoRequest {}

message GetPluginsInfoResponse {
    int32 code = 1;
    string message = 2;
    repeated PluginInfo plugins = 3;
}

message PluginInfo {
    string plugin_id = 1;
    string plugin_version = 2;
    int32 catalog_id = 3;
    string model_info = 4;          // model_info.json 原文
    repeated string algorithms = 5;
    int32 port = 6;
}
```

### 6.2 `plugin_runtime.proto`

**不变。** `PluginRuntimeService` 保持 Handshake / Execute / HealthCheck 三个 RPC，不新增 GetPluginsInfo。

### 6.3 `MasterHttp.proto`

`ListAlgorithms` 和 `ListModels` 保留 HTTP 端点不变，底层数据源按场景分流：

- `ListAlgorithms` → standalone 走 executor `ListAlgorithms`（`WorkerComponent` 注册表）；分布式走 `WorkerRegistry` push 聚合（Worker 经 `UpdateWorkerAlgorithms` 上报，按算法名计数 `worker_count`）。不统一走 `GetPluginsInfo`（rr 单 Worker 通道无法聚合多 Worker 的 `worker_count`）。
- `ListModels` → 走 `executor->GetPluginsInfo()`（standalone 查 SQLite；distributed rr 通道取任一 Worker）

## 7. Worker 侧变更

### 7.1 删除

| 文件 | 原因 |
|---|---|
| `src/worker/plugin_manager/PluginZipExtractor.cpp/h` | ZIP 解压由运维编排在 Worker 外完成 |
| `src/worker/plugin_manager/PluginMetaStore.cpp/h` | 由 SQLite 替代 |
| `WorkerApp::ExtractForStartup()` 调用 | 不再扫描 ZIP 目录 |
| `PluginConstants.h::kPluginZipDir` | 不再需要 |

### 7.2 修改

| 文件 | 变更 |
|---|---|
| `PluginRegistry.h` | `PluginRoute` 增 `catalogId`、`modelInfoJson`、`pluginVersion` 字段；`Register` 参数扩展 |
| `PluginRegService.cpp/h` | 构造函数去掉 `PluginMetaStore*` 参数；`RegisterModel` handler 写 SQLite 替代 PluginMetaStore；Handshake 后从 handshake response 提取 algorithms/version 写入 SQLite |
| `WorkerComponent.cpp/h` | 去掉 `m_metaStore`，改为持有 SQLite 连接；`ListPluginMetas()` 改为查 SQLite；`GetPluginsInfo()` 从 SQLite + PluginRegistry 聚合 |
| `WorkerApp::Start()` | 去掉 `ExtractForStartup("Worker")` 调用；初始化 SQLite |
| `WorkerServiceImpl.cpp/h` | 新增 `GetPluginsInfo` handler：查 WorkerComponent::GetPluginsInfo()（SQLite 聚合） |

### 7.3 SQLite 表结构

```sql
CREATE TABLE IF NOT EXISTS plugins (
    plugin_id       TEXT PRIMARY KEY,
    port            INTEGER NOT NULL,
    plugin_version  TEXT NOT NULL DEFAULT '1.0',
    catalog_id      INTEGER NOT NULL DEFAULT -1,
    model_info_json TEXT NOT NULL DEFAULT '',
    algorithms      TEXT NOT NULL DEFAULT '[]',  -- JSON array
    registered_at   TEXT NOT NULL DEFAULT (datetime('now')),
    updated_at      TEXT NOT NULL DEFAULT (datetime('now'))
);
```

### 7.4 WorkerComponent 构造函数（变更后）

```cpp
WorkerComponent::WorkerComponent()
    : m_registry(std::make_unique<PluginRegistry>())
    , m_regService(std::make_unique<PluginRegService>(m_registry.get()))
    // m_db 在 Start() 中初始化
{}
```

## 8. Master 侧变更

### 8.1 MasterServiceImpl

- `ListAlgorithms` handler：Standalone 走 executor `ListAlgorithms`（`WorkerComponent` 注册表）；分布式走 `WorkerRegistry::ListAlgorithms()`（push 聚合）。不统一走 `GetPluginsInfo`（详见 §3.14）。
- `ListModels` handler：走 `executor->GetPluginsInfo()`，从响应提取 `plugin_id + catalog_id + model_info`。

### 8.2 JobExecutor 接口

新增方法（替换 `ListPluginMetas`）：

```cpp
virtual std::vector<PluginInfo> GetPluginsInfo() const = 0;
```

`RpcJobExecutor::GetPluginsInfo()` 调 `WorkerService::GetPluginsInfo` RPC。

## 9. Standalone 侧变更

- `StandaloneMain` 中删除 `ExtractForStartup("Standalone")` 调用
- WorkerComponent 的 SQLite 存储插件信息
- Standalone 模式下 Master 通过 WorkerComponent::GetPluginsInfo() 直接获取（非 RPC）

## 10. 要删除的文件

> **Phase 1 已完成**：下列删除均已落地。

| 文件 | 原因 | 状态 |
|---|---|---|
| `plugins/model_loader/CMakeLists.txt` | loader 重建在 `src/plugins/ModelManager/Loader/` | ✅ 已删 |
| `plugins/model_loader/GenericDylibPlugin.cpp/h` | 逻辑合并到 ModelLoader | ✅ 已删 |
| `plugins/model_loader/plugin.yaml` | loader 不是独立插件包 | ✅ 已删 |
| `src/worker/plugin_manager/PluginZipExtractor.cpp/h` | 不再需要 ZIP 解压 | ✅ 已删 |
| `src/worker/plugin_manager/PluginMetaStore.cpp/h` | 由 Worker SQLite 替代 | ✅ 已删 |
| `src/plugins/PluginMeta.h` | JobExecutor 改用 GetPluginsInfo（Phase 4），PluginMeta 无引用 | ✅ 已删（Phase 4） |

## 11. 重命名范围

`src/plugin/` → `src/plugins/`

影响所有 `#include "plugin/xxx.h"` → `#include "plugins/xxx.h"`，涉及：

- `src/` 下所有引用 `plugin/IPlugin.h`、`plugin/PluginConstants.h`、`plugin/PluginMeta.h` 的源文件
- `src/plugins/host/` 内的文件
- 外部插件（`plugins/bellhop/`、`plugins/demo_model/`）
- CMakeLists.txt 中的 include 路径
- `dcp::plugin_sdk` header-only 库的 include 路径

## 12. 实施 Phase

> 状态：Phase 1 ✅ ｜ Phase 2 ⚠️（偏离）｜ Phase 3 ✅（gRPC 构建选项 TODO）｜ Phase 4 ✅ ｜ Phase 5 🟡 ｜ Phase 6 ❌

### Phase 1：目录重命名 + 删除无用代码 ✅

- `src/plugin/` -> `src/plugins/`，全局 `#include "plugin/` -> `#include "plugins/`
- 删除 `PluginZipExtractor.cpp/h`、`PluginMetaStore.cpp/h`
- 删除 `kPluginZipDir` 常量
- 删除 `WorkerApp::ExtractForStartup()` 调用、`StandaloneMain` 对应调用
- `PluginRegService` 去掉 `PluginMetaStore*` 依赖、`WorkerComponent` 去掉 `m_metaStore`

### Phase 2：ModelLoader 重建 ⚠️（偏离原设计）

- 原设计：`src/plugins/loader/` 独立 `libdcp_model_loader.so` + C ABI（4 函数）+ dlsym
- **实际**：`ModelLoader` C++ 类编入 `dcp_model_manager`（`src/plugins/ModelManager/Loader/`），无 .so、无 C ABI
- `GenericDylibPlugin` 逻辑合并到 ModelLoader
- 旧 `plugins/model_loader/` 目录已删

### Phase 3：`dcp_model_manager` 新建 ✅

- `src/plugins/ModelManager/` 新建 CMakeLists.txt，`ModelLoader.cpp` 直接编入可执行文件
- `ModelManagerMain.cpp`（gflags CLI + 模式分发）
- `ModelManagerService`（brpc PluginRuntimeService 直实现，调 ModelLoader）
- `RegistrationHelper`（Worker 自注册）
- ⚠️ gRPC 构建时选择（`-DDCP_RPC_BACKEND=grpc`）仍 TODO

### Phase 4：Worker SQLite + GetPluginsInfo + Master 适配 ✅

- Worker 引入 SQLite，`RegisterModel` handler 写入 SQLite（`InitDatabase/SavePlugin/DeletePlugin`）
- `WorkerService::GetPluginsInfo` RPC + 实现（查 SQLite 聚合）
- Master `ListModels` + `ResolvePluginId` 改走 `executor->GetPluginsInfo()`
- `JobExecutor` 接口：`ListPluginMetas` 替换为 `GetPluginsInfo`；`RpcJobExecutor` 实现（rr 通道调 WorkerService::GetPluginsInfo）
- Worker 侧 catalog-id 路由：`PluginRoute` 增 `catalogId` + `Register` 扩参 + `FindPluginIdById` 走注册表索引（`FindPluginById`）
- 删除 `PluginMeta.h`（接口返回类型改 `dcp::v1::PluginInfo`）
- 注：`ListAlgorithms` 保持走 `WorkerRegistry` 聚合（多 Worker `worker_count`），Master 端改 `IsLocalMode` 显式分支而非空返回探针，未改走 `GetPluginsInfo`

### Phase 5：Standalone 适配 + 清理 ✅

- `ExtractForStartup` 已删 ✅
- Standalone `WorkerComponent` 初始化 SQLite ✅（`StandaloneApp::Start()` 调用 `InitDatabase`）
- 旧 `PluginMeta` 结构体已随 Phase 4 清理 ✅
- Standalone 端到端测试：`MasterEndToEndTest` 覆盖 ✅

### Phase 6：测试 ✅

- ModelLoader 单元测试（`dcp_model_loader_test`）✅
- Master 聚合测试（`ListModels`/`ResolvePluginId` 经 `GetPluginsInfo`）：`MasterServiceTest` 覆盖 ✅
- Worker catalog-id 路由：`PluginRegistryTest.CatalogIdRouting` + `WorkerComponentTest.RegisterAndExecuteByCatalogId` ✅
- `dcp_worker_service_impl_test`：Phase 3 构造函数变更后已修复 ✅（worker suite 5/5 全绿）
- Worker SQLite + GetPluginsInfo 专项测试：`WorkerComponentTest.PluginsInfoFromSqlite` + `DeletePluginRemovesFromSqlite` ✅
- Standalone e2e：`MasterEndToEndTest` 覆盖 HTTP API 全链路（3/3）；catalog-id 路由 e2e 含于 `WorkerComponentTest.RegisterAndExecuteByCatalogId` ✅