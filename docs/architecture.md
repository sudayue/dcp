# DCP 系统架构设计文档

## 1. 概述

DCP（Distributed Compute Platform）是基于 brpc 的分布式计算平台，采用单 Master 多 Worker 架构，支持跨机器部署和水平扩展。当前计算任务为 Bellhop 高斯束传播损失（TL）计算。

### 1.1 设计目标

- 单 Master 进程、多 Worker 进程的分布式计算框架
- Worker 支持跨机器部署（多节点水平扩展）
- 单个作业直接调度到一个 Worker 执行，支持状态查询与结果回收
- Client 通过 HTTP + JSON 向 Master 提交计算请求

### 1.2 设计原则

- Master 主动推送作业（Push），通过 brpc `file://` 命名服务实现自动负载均衡
- 南北向协议分离：Client 到 Master 使用 HTTP+JSON，Master 到 Worker 使用 brpc RPC
- 控制面与数据面解耦：调度控制走 RPC/HTTP，任务数据走共享存储引用

---

## 2. 总体架构

```
+--------------------------+          +-----------------------------+
|      Job Client/API      | --HTTP-> |           Master           |
|   (HTTP + JSON Request)  |          | - HTTP Gateway (8710)       |
+--------------------------+          | - JobRuntime                |
                                      | - MasterServiceImpl         |
                                      | - PluginLoader              |
                                      +-------------+----------------+
                                                    ^
                                                    | brpc RPC
                                                    v
                     +----------------+   +----------------+   +----------------+
                     |    Worker-1    |   |    Worker-2    |   |    Worker-N    |
                     | - Register     |   | - Register     |   | - Register     |
                     | - ExecuteJob   |   | - ExecuteJob   |   | - ExecuteJob   |
                     | - PluginLoader |   | - PluginLoader |   | - PluginLoader |
                     +----------------+   +----------------+   +----------------+
```

### 核心流程

1. Client 使用 HTTP+JSON 向 Master 提交 Job（指定 algorithm）
2. Worker 启动后加载插件，向 Master 注册并上报支持的算法列表
3. Master 按算法名选择对应的 Channel，通过 brpc RPC 调用 Worker 的 ExecuteJob（Push 模式）
4. Worker 通过 PluginLoader 调用算法插件执行计算
5. Worker 执行完成后返回结果给 Master
6. Master 更新作业状态，存储结果
7. Client 可随时通过 HTTP 查询作业状态与结果

---

## 3. 角色职责

### 3.1 Master

| 组件 | 文件 | 职责 |
|------|------|------|
| MasterApp | `MasterApp.h/cpp` | 应用生命周期管理，启动 brpc Server，初始化 JobRuntime |
| MasterServiceImpl | `service/MasterServiceImpl.h/cpp` | 统一服务实现：HTTP RESTful 路由 + RPC 服务（Worker 注册、作业分发） |
| JobRuntime | `runtime/JobRuntime.h/cpp` | 核心：统一管理 Job/Worker 运行时状态，Worker 列表文件维护，算法路由 |

### 3.2 Worker

| 组件 | 文件 | 职责 |
|------|------|------|
| WorkerApp | `WorkerApp.h/cpp` | 应用生命周期：插件加载、注册、RPC Server 启动 |
| WorkerServiceImpl | `service/WorkerServiceImpl.h/cpp` | RPC 服务：接收 Master 推送的 ExecuteJob 请求，调用插件执行 |
| WorkerSchedulerClient | `runtime/WorkerSchedulerClient.h/cpp` | 与 Master 通信的调度客户端（注册/注销） |
| PluginLoader | `common/plugin/PluginLoader.h/cpp` | 算法插件加载器：扫描 .so 文件，dlopen 加载，调用插件计算 |

### 3.3 公共模块

| 组件 | 文件 | 职责 |
|------|------|------|
| DcpPluginApi | `common/plugin/DcpPluginApi.h` | 插件 C ABI 接口定义，第三方算法需实现此接口 |
| ResultCleanup | `common/cleanup/ResultCleanup.h/cpp` | 结果文件清理：按保留时间清理过期结果 |
| JobModel | `common/model/JobModel.h` | Job 数据模型定义 |

---

## 4. 接口设计

### 4.1 北向接口（HTTP API）

| 接口 | 方法 | 说明 |
|------|------|------|
| `/api/v1/jobs/submit` | POST | 提交作业（algorithm 在 Body 中指定） |
| `/api/v1/jobs/status` | GET | 查询作业状态（job_id 通过 query 参数指定） |
| `/api/v1/algorithms` | GET | 查询可用算法列表及对应的 Worker 数量 |
| `/api/v1/maintenance/cleanup` | POST | 清理过期结果文件 |

#### 4.1.1 提交作业

**请求**：
```bash
POST /api/v1/jobs/submit
Content-Type: application/json

{
  "algorithm": "bellhop-tl",
  "input_payload": "{ ... }"  // 算法输入 JSON 字符串
}
```

**响应**：
```json
{
  "code": 0,
  "message": "OK",
  "job_id": "550e8400-e29b-41d4-a716-446655440000",
  "status": "RUNNING"
}
```

#### 4.1.2 查询作业状态

**请求**：
```bash
GET /api/v1/jobs/status?job_id=550e8400-e29b-41d4-a716-446655440000
```

**响应**（成功 - 结果存文件）：
```json
{
  "code": 0,
  "message": "OK",
  "job_id": "550e8400-e29b-41d4-a716-446655440000",
  "status": "SUCCESS",
  "result_ref": "outputs/result_550e8400...json"
}
```

**响应**（成功 - 结果存原始数据）：
```json
{
  "code": 0,
  "message": "OK",
  "job_id": "550e8400-e29b-41d4-a716-446655440000",
  "status": "SUCCESS",
  "result_data": { ... }
}
```

#### 4.1.3 查询算法列表

**请求**：
```bash
GET /api/v1/algorithms
```

**响应**：
```json
{
  "code": 0,
  "message": "OK",
  "algorithms": [
    {"name": "bellhop-tl", "worker_count": 3},
    {"name": "kraken-nm", "worker_count": 2}
  ]
}
```

### 4.2 南向接口（brpc RPC）

基于 `scheduler.proto` 定义，包含两个服务：

**SchedulerService**（Worker -> Master）：

| 接口 | 说明 |
|------|------|
| RegisterWorker | Worker 注册，Master 将 endpoint 写入 `workers.{algorithm}.list`，上报 `supported_algorithms` |
| UnregisterWorker | Worker 主动注销 |

**WorkerService**（Master -> Worker）：

| 接口 | 说明 |
|------|------|
| ExecuteJob | Master 主动推送作业给 Worker 执行，Worker 调用插件计算并返回结果 |

### 4.3 错误码

| 错误码 | 枚举值 | 含义 |
|--------|--------|------|
| 0 | kOk | 成功 |
| 1001 | kInvalidArgument | 请求参数无效 |
| 1002 | kNotFound | 资源不存在 |
| 1003 | kConflict | 资源状态冲突 |
| 2001 | kInternal | 服务内部错误 |
| 2002 | kUnavailable | 服务不可用 |
| 2003 | kTimeout | 操作超时 |

---

## 5. 数据模型

### 5.1 关键实体

**Job（作业）**：

| 字段 | 类型 | 说明 |
|------|------|------|
| jobId | string | 作业唯一标识（UUID） |
| algorithm | string | 算法名称（如 "bellhop-tl"） |
| state | JobState | 作业状态（kRunning/kFailed/kRef/kData） |
| payloadJson | string | 输入 JSON |
| result | string | 结果（文件路径或原始数据） |
| message | string | 结果消息或错误信息 |

**Worker**：

| 字段 | 类型 | 说明 |
|------|------|------|
| endpoint | string | Worker 端点地址（唯一标识） |
| supported_algorithms | [string] | 支持的算法列表 |

健康检查由 BRPC 内置 `/health` 接口负责，`workers.{algorithm}.list` 仅在 Register/Unregister 时更新。

### 5.2 Job 状态机

```
RUNNING ──→ kFailed (失败)
         ├──→ kRef (成功，结果存文件路径)
         └──→ kData (成功，结果存原始数据)
```

状态说明：

| 内部状态 | 对外显示 | 含义 |
|----------|----------|------|
| kRunning | RUNNING | 执行中：作业已创建并正在 Worker 上执行 |
| kFailed | FAILED | 失败：作业执行失败 |
| kRef | SUCCESS | 成功：结果存储在文件中，返回文件路径 |
| kData | SUCCESS | 成功：结果直接返回原始数据 |

### 5.3 Job 状态转移规则

- 创建后立即为 `kRunning`（对外显示 RUNNING）
- 执行失败后转为 `kFailed`（对外显示 FAILED）
- 执行成功后根据插件返回：
  - 转为 `kRef`：结果存储在文件中，`result` 字段为文件路径
  - 转为 `kData`：结果直接返回，`result` 字段为原始 JSON 数据

---

## 6. 作业分发架构

### 6.1 同步调度模式

Master 使用同步 bthread RPC 调用 Worker 的 `ExecuteJob`，利用 brpc 内置的超时/重试机制。

```
Master
    │
    ├── SubmitJob
    │       │
    │       └── 启动 bthread 执行 JobRoutine
    │               │
    │               └── 同步 RPC 调用 Worker ExecuteJob
    │                       │
    │                       ├── brpc Channel 内置重试（max_retry=3）
    │                       │
    │                       ├── brpc 备份请求（backup_request_ms）
    │                       │
    │                       └── Worker 执行作业
    │                               │
    │                               └── 返回结果
    │
    └── CompleteJob 更新状态
```

### 6.2 重试分层

| 层级 | 职责 | 机制 |
|------|------|------|
| brpc Channel | 网络层重试 | max_retry=3，处理连接失败、超时 |
| JobRuntime 状态机 | 业务层重试 | maxRetry=5，处理业务失败 |

**网络重试**（brpc 内置）：
- 连接失败自动重试
- 超时自动重试
- 可配置 backup_request_ms 实现对冲请求

**业务状态管理**：
- JobRuntime 仅维护单 Job 三态：RUNNING / SUCCESS / FAILED
- 计算结果返回后立即收敛到终态，不再支持取消态和排队态

### 6.3 关键组件

**分发通道**：
- 使用 brpc Channel + `file://` 命名服务初始化
- brpc 自动管理 Worker 选择和负载均衡
- 当 `workers.list` 文件更新时，brpc 自动重新加载
- 支持配置负载均衡策略（round_robin、la、random 等）
- 启用熔断器自动隔离故障节点
- 启用应用层健康检查（brpc 内置 `/health` 接口）
- 提供 DispatchSync 同步调用接口

**JobRuntime**：
- 管理 Job 状态机
- 负责作业元数据、输入载荷和结果引用的生命周期

### 6.4 容错机制

- **brpc 内置重试**：max_retry=3，处理网络层失败
- **业务状态机重试**：maxRetry=5，指数退避
- **Worker 离线检测**：BRPC /health 健康检查 + 熔断器自动隔离故障节点
- **熔断器**：brpc 内置熔断器自动隔离故障节点

---

## 7. Bellhop 算法模块

### 7.1 模块结构

```
bellhop-ly-main/
├── include/              # 公共头文件
│   ├── bhc_interface.h   # 核心接口类
│   └── bhc_params.h      # 参数结构定义
├── src/algorithm/        # 核心算法
│   ├── run.cpp           # 主运行逻辑
│   ├── trace.cpp         # 射线追踪
│   └── ...
└── src/module/           # 输入输出模块
```

### 7.2 核心接口 `bhc_interface`

```cpp
bhc_interface interface;

// 参数设置
interface.set_Freq(100.0);
interface.set_Angle(-90, 90, 181);
interface.set_Sz(0, 100, 11);
interface.set_Rr(0, 10000, 101);

// 执行计算
interface.run();

// 导出结果
interface.export_tlt(outputPath);
```

### 7.3 运行模式

| 模式 | 说明 |
|------|------|
| R | 射线模式 |
| C | 相干传播损失 |
| I | 非相干传播损失 |
| S | 半相干传播损失 |
| E | 本征声线 |
| A | 到达结构 |

### 7.4 BellhopAdapter 适配层

BellhopAdapter 负责将 DCP 任务负载转换为 Bellhop 输入并执行计算：

1. **配置解析**：支持单个 `bellhop` 对象和 `bellhopCases` 数组两种 JSON 格式
2. **执行计算**：调用 `bhc_interface` 执行 Bellhop 计算
3. **结果导出**：解析 TL 文件，导出为 JSON 格式结果

支持的输入格式：
- `bellhopCases` 数组：多 case 批量执行
- `bellhop` 对象：单个 case 执行
- 无配置时使用 `config/bellhop_default.json` 默认配置

---

## 8. 部署配置

### 8.1 Master 启动

```bash
./build/debug/src/master/dcp_master
```

配置文件：`config/master.conf`（gflags 格式）

### 8.2 Worker 启动

```bash
./build/debug/src/worker/dcp_worker
```

配置文件：`config/worker.conf`（gflags 格式）

### 8.3 治理参数配置

**Master 治理参数**（governance）：

| 参数 | 默认值 | 说明 |
|------|--------|------|
| connect_timeout_ms | 3000 | RPC 连接超时（毫秒） |
| task_timeout_ms | 120000 | 任务执行超时（毫秒） |
| max_retry | 3 | RPC 最大重试次数 |
| backup_request_ms | 60000 | 备份请求延迟（毫秒） |
| max_concurrency | 10 | 最大并发任务数 |
| retry_interval_sec | 30 | 业务重试间隔（秒） |

**Worker 治理参数**（governance）：

| 参数 | 默认值 | 说明 |
|------|--------|------|
| connect_timeout_ms | 3000 | RPC 连接超时（毫秒） |
| task_timeout_ms | 120000 | 任务执行超时（毫秒） |
| max_concurrency | 4 | 最大并发任务数 |

---

## 9. 项目目录结构

```
dcp/
├── src/
│   ├── master/              # Master 服务
│   │   ├── runtime/          # JobRuntime（统一管理Job/Worker状态）
│   │   ├── service/          # MasterServiceImpl（统一HTTP+RPC服务）
│   │   └── proto/            # HTTP 服务 proto 定义
│   ├── worker/               # Worker 服务
│   │   ├── runtime/          # WorkerSchedulerClient
│   │   ├── service/          # WorkerServiceImpl
│   │   └── WorkerApp.h/cpp   # 应用入口
│   ├── common/               # 公共模块
│   │   ├── proto/            # Protobuf 定义（scheduler.proto）
│   │   ├── model/            # 数据模型（JobModel）
│   │   ├── plugin/           # 插件系统（DcpPluginApi.h, PluginLoader）
│   │   ├── cleanup/          # 结果清理（ResultCleanup）
│   │   └── service/          # 公共服务
│   └── algorithm/            # Bellhop 算法
│       └── bellhop-ly-main/  # Bellhop 高斯束计算库
├── plugins/                  # 算法插件目录
│   └── bellhop/              # Bellhop 插件实现
│       ├── BellhopPlugin.cpp
│       └── CMakeLists.txt
├── test/                     # 测试代码
├── docs/                     # 文档
├── bin/                      # 构建脚本
├── config/                   # 配置文件
│   ├── master.conf           # Master gflags 配置
│   ├── worker.conf           # Worker gflags 配置
│   ├── workers.list          # 兜底 Worker 列表
│   └── workers.{algorithm}.list  # 按算法分组的 Worker 列表
├── scripts/                  # 工具脚本
│   ├── deploy/               # 集群部署脚本
│   └── release/              # 发布打包脚本
└── third_party/              # 三方依赖
```

---

## 10. 插件化架构

### 10.1 设计目标

- 框架不解析任何算法参数（输入 JSON 透传给插件）
- 框架不感知输出结构（结果 JSON 由插件生成）
- 插件通过纯 C ABI 接口交互，无 C++ ABI 风险
- Master 按算法名维护独立 Channel，精确路由到支持目标算法的 Worker

### 10.2 插件接口

第三方算法需实现 `DcpPluginApi.h` 定义的接口：

| 函数 | 必须/可选 | 说明 |
|------|----------|------|
| `dcp_plugin_api_version()` | 必须 | 返回 API 版本号，版本不匹配时框架拒绝加载 |
| `dcp_plugin_name()` | 必须 | 返回算法名称（如 "bellhop-tl"），作为注册 key |
| `dcp_plugin_compute(input, output)` | 必须 | 核心计算：接收 JSON，返回 JSON |
| `dcp_plugin_free(ptr)` | 必须 | 释放插件分配的内存 |
| `dcp_plugin_description()` | 可选 | 返回算法描述 |
| `dcp_plugin_result_extension()` | 可选 | 返回结果文件扩展名，为空则结果不落盘 |

### 10.3 插件加载流程

1. Worker 启动时扫描 `plugin_dir` 下所有 `.so` 文件
2. `dlopen` 加载，`dlsym` 获取函数指针
3. 校验 `dcp_plugin_api_version()` 返回值
4. 按 `dcp_plugin_name()` 注册到 PluginLoader 内部 map
5. Worker 注册时上报 `supported_algorithms` 列表给 Master

### 10.4 算法路由机制

```
Client 请求 (algorithm="bellhop-tl")
    │
    v
Master: GetChannelForAlgorithm("bellhop-tl")
    │
    v
选择 workers.bellhop-tl.list 对应的 Channel
    │
    v
brpc file:// 命名服务自动选择 Worker
    │
    v
Worker: PluginLoader.Compute("bellhop-tl", inputJson)
```

每个算法维护独立的 `workers.{algorithm}.list` 文件，brpc `file://` 命名服务自动监控文件变化，实现动态负载均衡。
