# DCP 系统架构设计文档

## 1. 概述

DCP（Distributed Compute Platform）是基于 brpc 的分布式计算平台，采用单 Manager 多 Worker 架构，支持跨机器部署和水平扩展。当前计算任务为 Bellhop 高斯束传播损失（TL）计算。

### 1.1 设计目标

- 单 Manager 进程、多 Worker 进程的分布式计算框架
- Worker 支持跨机器部署（多节点水平扩展）
- 作业可拆分为多个任务并发执行，支持失败重试与进度查询
- Client 通过 HTTP + JSON 向 Manager 提交计算请求

### 1.2 设计原则

- Manager 主动推送任务（Push），通过 brpc `file://` 命名服务实现自动负载均衡
- 南北向协议分离：Client 到 Manager 使用 HTTP+JSON，Manager 到 Worker 使用 brpc RPC
- 控制面与数据面解耦：调度控制走 RPC/HTTP，任务数据走共享存储引用

---

## 2. 总体架构

```
+--------------------------+          +-----------------------------+
|      Job Client/API      | --HTTP-> |           Manager           |
|   (HTTP + JSON Request)  |          | - HTTP Gateway (8710)       |
+--------------------------+          | - TaskDispatcher            |
                                      | - WorkerRegistry            |
                                      | - ManagerStore (Memory)     |
                                      +-------------+----------------+
                                                    ^
                                                    | brpc RPC
                                                    v
                     +----------------+   +----------------+   +----------------+
                     |    Worker-1    |   |    Worker-2    |   |    Worker-N    |
                     | - Register     |   | - Register     |   | - Register     |
                     | - Heartbeat    |   | - Heartbeat    |   | - Heartbeat    |
                     | - ExecuteTask  |   | - ExecuteTask  |   | - ExecuteTask  |
                     +----------------+   +----------------+   +----------------+
```

### 核心流程

1. Client 使用 HTTP+JSON 向 Manager 提交 Job
2. Worker 启动后向 Manager 注册并周期心跳
3. Manager 通过 TaskDispatcher 使用 Round Robin 策略分发任务给 Worker（Push 模式）
4. Worker 执行 Bellhop 计算后通过 ReportResult 上报结果
5. Manager 更新任务/作业状态，直至 Job 结束
6. Client 可随时通过 HTTP 查询作业状态与结果

---

## 3. 角色职责

### 3.1 Manager

| 组件 | 文件 | 职责 |
|------|------|------|
| ManagerApp | `ManagerApp.h/cpp` | 应用生命周期管理，启动 brpc Server，注册 RESTful 路由 |
| ManagerService | `ManagerService.h/cpp` | 核心业务编排：参数校验、状态机驱动、调度触发 |
| ManagerHttpServiceImpl | `ManagerHttpServiceImpl.h/cpp` | HTTP 传输层适配：JSON 解析、统一响应输出 |
| SchedulerServiceImpl | `SchedulerServiceImpl.h/cpp` | 南向 RPC 服务：Worker 注册、心跳、结果上报 |
| TaskDispatcher | `core/TaskDispatcher.h/cpp` | 任务分发：通过 brpc Channel 异步调用 Worker 的 ExecuteTask |
| WorkerRegistry | `core/WorkerRegistry.h/cpp` | Worker 注册表：管理 `workers.list` 文件供 brpc `file://` 命名服务使用 |
| LeaseManager | `core/LeaseManager.h/cpp` | 租约管理：超时扫描与任务回收 |
| RetryPolicy | `core/RetryPolicy.h/cpp` | 重试策略：指数退避 |
| ManagerStore | `store/ManagerStore.h/cpp` | Job/Task 内存态存储与状态机迁移 |
| WorkerStore | `store/WorkerStore.h/cpp` | Worker 注册信息与心跳状态存储 |

### 3.2 Worker

| 组件 | 文件 | 职责 |
|------|------|------|
| WorkerApp | `WorkerApp.h/cpp` | 应用生命周期：注册、心跳循环、RPC Server 启动 |
| WorkerRuntime | `runtime/WorkerRuntime.h/cpp` | 运行时核心：bthread 协程执行任务、并发控制 |
| WorkerServiceImpl | `service/WorkerServiceImpl.h/cpp` | RPC 服务：接收 Manager 推送的 ExecuteTask 请求 |
| BrpcSchedulerClient | `runtime/BrpcSchedulerClient.h/cpp` | 与 Manager 通信的 brpc 客户端 |
| BellhopAdapter | `adapter/BellhopAdapter.h/cpp` | Bellhop 算法适配：JSON 解析、执行、TL 结果导出 |

---

## 4. 接口设计

### 4.1 北向接口（HTTP API）

基于 `ManagerHttp.proto` 定义，通过 brpc RESTful 映射：

| 接口 | 方法 | 说明 |
|------|------|------|
| `/api/v1/jobs/bellhop-tl` | POST | 提交 Bellhop TL 作业 |
| `/api/v1/jobs/{jobId}` | GET | 查询作业状态 |
| `/api/v1/jobs/cancel` | POST | 取消作业（jobId in body） |
| `/api/v1/cleanup` | POST | 清理过期结果文件 |

通用响应格式：

```json
{
  "code": 0,
  "message": "OK",
  "requestId": "req-xxx",
  "data": { ... }
}
```

### 4.2 南向接口（brpc RPC）

基于 `scheduler.proto` 定义，包含两个服务：

**SchedulerService**（Worker -> Manager）：

| 接口 | 说明 |
|------|------|
| RegisterWorker | Worker 注册，Manager 将 endpoint 写入 `workers.list` |
| Heartbeat | 心跳上报，维持在线状态 |
| UnregisterWorker | Worker 主动注销 |
| ReportResult | 上报任务执行结果 |

**WorkerService**（Manager -> Worker）：

| 接口 | 说明 |
|------|------|
| ExecuteTask | Manager 主动推送任务给 Worker 执行 |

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
| jobId | string | 作业唯一标识 |
| status | JobStatus | 作业状态 |
| taskTotal | int | 总任务数 |
| taskSuccess | int | 成功任务数 |
| taskFailed | int | 失败任务数 |
| progress | double | 进度百分比 [0, 100] |
| resultRef | string | 结果数据引用 |

**Task（任务）**：

| 字段 | 类型 | 说明 |
|------|------|------|
| taskId | string | 任务唯一标识 |
| jobId | string | 所属作业 ID |
| algorithm | string | 算法类型（如 "bellhop-tl"） |
| payloadJson | string | 输入数据 JSON |
| status | TaskStatus | 任务状态 |
| attempt | uint32 | 当前尝试次数 |
| resultRef | string | 结果数据引用 |

**Worker**：

| 字段 | 类型 | 说明 |
|------|------|------|
| endpoint | string | Worker 端点地址（唯一标识） |
| online | bool | 是否在线 |
| runningTaskCount | uint32 | 正在运行的任务数 |
| idleSlotCount | uint32 | 空闲槽位数 |
| lastHeartbeatMs | uint64 | 最后心跳时间戳 |

### 5.2 Task 状态机

```
PENDING ──→ RUNNING ──→ SUCCESS
                    └──→ FAILED
        └──→ CANCELING ──→ CANCELED
```

状态说明：

| 状态 | 含义 |
|------|------|
| PENDING | 待分配：任务已创建，等待分发 |
| RUNNING | 执行中：Worker 已接收任务并开始执行 |
| SUCCESS | 成功：任务执行成功 |
| FAILED | 失败：任务执行失败或超过最大重试次数 |
| CANCELING | 取消中：任务正在被取消，等待 Worker 确认 |
| CANCELED | 已取消：任务已被取消 |

Push 模式下状态直接从 PENDING 转换为 RUNNING，无需 LEASED 中间状态。

### 5.3 Job 状态聚合规则

- 存在取消任务 -> CANCELED
- 否则存在失败任务 -> FAILED
- 全部成功 -> SUCCESS
- 存在 RUNNING 任务 -> RUNNING
- 否则 -> PENDING

---

## 6. 任务分发架构

### 6.1 同步调度模式

Manager 使用同步 bthread RPC 调用 Worker 的 ExecuteTask，利用 brpc 内置的超时/重试/备份请求机制。

```
Manager
    │
    ├── SubmitJob
    │       │
    │       ├── 设置任务状态为 RUNNING
    │       │
    │       └── 启动 bthread 执行 TaskRoutine
    │               │
    │               └── TaskDispatcher::DispatchSync（同步 RPC）
    │                       │
    │                       ├── brpc Channel 内置重试（max_retry=3）
    │                       │
    │                       ├── brpc 备份请求（backup_request_ms）
    │                       │
    │                       └── Worker 执行任务
    │                               │
    │                               └── 返回结果
    │
    └── CompleteTask 更新状态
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

**业务重试**（状态机驱动）：
- 任务失败后状态回到 PENDING
- 设置 nextRetryTimeSec 延迟重试
- 后台扫描线程定期检查可重试任务

### 6.3 关键组件

**TaskDispatcher**：
- 使用 brpc Channel + `file://` 命名服务初始化
- brpc 自动管理 Worker 选择和负载均衡
- 当 `workers.list` 文件更新时，brpc 自动重新加载
- 支持配置负载均衡策略（round_robin、la、random 等）
- 启用熔断器自动隔离故障节点
- 启用应用层健康检查（brpc 内置 `/health` 接口）
- 提供 DispatchSync 同步调用接口

**JobRuntime**：
- 管理 Job/Task 状态机
- 业务重试由状态机驱动
- 后台扫描线程检查可重试任务

### 6.4 容错机制

- **brpc 内置重试**：max_retry=3，处理网络层失败
- **业务状态机重试**：maxRetry=5，指数退避
- **Worker 离线检测**：心跳超时后标记离线，brpc 自动隔离故障节点
- **任务取消**：支持 Job 级别取消，CANCELING 状态等待 Worker 确认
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
- 无配置时使用 `config/bellhop_default.yaml` 默认配置

---

## 8. 部署配置

### 8.1 Manager 启动

```bash
./build/debug/src/manager/dcp_manager
```

配置文件：`config/manager.yaml`

### 8.2 Worker 启动

```bash
./build/debug/src/worker/dcp_worker
```

配置文件：`config/worker.yaml`

### 8.3 治理参数配置

**Manager 治理参数**（governance）：

| 参数 | 默认值 | 说明 |
|------|--------|------|
| connect_timeout_ms | 3000 | RPC 连接超时（毫秒） |
| task_timeout_ms | 120000 | 任务执行超时（毫秒） |
| max_retry | 3 | RPC 最大重试次数 |
| backup_request_ms | 60000 | 备份请求延迟（毫秒） |
| max_concurrency | 10 | 最大并发任务数 |
| heartbeat_timeout_sec | 15 | 心跳超时（秒） |
| lease_timeout_sec | 60 | 租约超时（秒） |
| retry_interval_sec | 30 | 业务重试间隔（秒） |

**Worker 治理参数**（governance）：

| 参数 | 默认值 | 说明 |
|------|--------|------|
| heartbeat_interval_sec | 5 | 心跳间隔（秒） |
| connect_timeout_ms | 3000 | RPC 连接超时（毫秒） |
| task_timeout_ms | 120000 | 任务执行超时（毫秒） |
| max_concurrency | 4 | 最大并发任务数 |

---

## 9. 项目目录结构

```
dcp/
├── src/
│   ├── manager/              # Manager 服务
│   │   ├── core/             # 核心组件（TaskDispatcher, WorkerRegistry, LeaseManager）
│   │   ├── store/            # 存储层（ManagerStore, WorkerStore, ShardPolicy）
│   │   └── proto/            # HTTP 服务 proto 定义
│   ├── worker/               # Worker 服务
│   │   ├── runtime/          # 运行时（WorkerRuntime, BrpcSchedulerClient）
│   │   ├── service/          # RPC 服务（WorkerServiceImpl）
│   │   └── adapter/          # 算法适配（BellhopAdapter）
│   ├── common/               # 公共模块
│   │   ├── proto/            # Protobuf 定义（scheduler.proto）
│   │   ├── model/            # 数据模型（JobModel）
│   │   ├── error/            # 错误处理（ErrorCode）
│   │   ├── config/           # 配置加载（ConfigLoader）
│   │   └── cleanup/          # 结果清理（ResultCleanup）
│   └── algorithm/            # Bellhop 算法
│       └── bellhop-ly-main/  # Bellhop 高斯束计算库
├── test/                     # 测试代码
├── docs/                     # 文档
├── bin/                      # 构建脚本
├── config/                   # 配置文件
├── scripts/                  # 工具脚本
│   ├── deploy/               # 集群部署脚本
│   └── release/              # 发布打包脚本
└── third_party/              # 三方依赖（brpc, yaml-cpp）
```
