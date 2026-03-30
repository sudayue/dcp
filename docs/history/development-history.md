# DCP 开发历史归档

本文档归档了 DCP 项目的开发历程，记录各 Phase 的实施内容。

---

## Phase 概览

| Phase | 目标 | 状态 |
|-------|------|------|
| Phase1 | 工程与协议基线 | 已完成 |
| Phase2 | 最小可用闭环 | 已完成 |
| Phase3 | 调度与容错 | 已完成 |
| Phase4 | 持久化与恢复 | 已完成 |
| Phase5 | 多节点稳定与可观测 | 已完成 |
| Phase6 | 性能优化与发布 | 已完成 |

---

## Phase1: 工程与协议基线

### 目标
- 构建脚本统一
- 三方依赖架构选择与校验
- northbound API 草案
- southbound proto 初版
- 统一错误模型
- gtest 基线与 smoke test

### 交付内容

**构建与脚本**
- `bin/build.sh`: 构建入口，支持 debug/release
- （历史）曾使用 `bin/verify_third_party.sh` 校验 vendored 依赖；现已移除，统一为容器内 `find_package`。

**工程骨架**
- `CMakeLists.txt`: 项目主构建文件，C++17，架构自动检测
- `src/master/MasterMain.cpp`: Master 最小启动程序
- `src/worker/WorkerMain.cpp`: Worker 最小启动程序
- `src/common/error/*`: 统一错误码与响应模型

**协议与文档**
- `src/common/proto/scheduler.proto`: Worker RPC 协议初版
- HTTP 接口草案（提交作业、查询状态）

---

## Phase2: 最小可用闭环

### 目标
- Master 提供提交/查询能力
- 内存态 Job/Task Store
- Worker 支持注册、心跳、拉取任务、执行、上报
- Bellhop 适配器雏形

### 交付内容

**Master 核心服务**
- `MasterService.h/cpp`: 业务逻辑（参数校验、状态机驱动）
- `MasterApp.h/cpp`: 应用启动（brpc Server、路由注册）
- `MasterHttpServiceImpl.h/cpp`: HTTP 服务（JSON 解析、统一响应）
- `SchedulerServiceImpl.h/cpp`: RPC 服务
- `store/InMemoryStore.h/cpp`: 内存存储

**Worker 执行链路**
- `runtime/WorkerRuntime.h/cpp`: 运行时核心
- `runtime/WorkerSchedulerClient.h/cpp`: RPC 客户端
- `adapter/BellhopAdapter.h/cpp`: Bellhop 适配器

**HTTP 接口**
- `POST /api/v1/jobs/bellhop-tl`: 提交作业
- `GET /api/v1/jobs/status?job_id={jobId}`: 查询状态

---

## Phase3: 调度与容错

### 目标
- 指数退避重试与幂等去重
- 取消任务链路

### 实现内容
- **RetryPolicy**: 指数退避重试，最大重试 5 次，间隔序列可配置
- **取消任务**: Job 级别取消，CANCELING 状态等待 Worker 确认
- Task 状态机：新增 CANCELING/CANCELED 状态

---

## Phase4: 持久化与恢复

### 目标
- 元数据持久化（SQLite）
- 事件日志
- 启动恢复流程
- 状态一致性对账

### 实现内容
- SQLite 存储接入（IStore 抽象层）
- append-only 事件日志
- Master 启动恢复
- 状态对账工具

---

## Phase5: 多节点稳定与可观测

### 目标
- 多节点部署脚本
- 集群管理

### 实现内容
- `scripts/deploy/` 目录下部署脚本（start_cluster.sh、stop_cluster.sh、status.sh）
- 集群配置管理（cluster.conf）
- 节点状态监控
- 结果文件清理接口（CleanupResults）

---

## Phase6: 性能优化与发布

### 目标
- 性能优化
- 发布打包脚本

### 实现内容
- Master 热点锁优化
- Worker 并发模型调优（bthread 协程）
- 发布打包脚本（scripts/release/）

---

## 重构与简化历程

项目在开发过程中进行了多次重构和简化：

### brpc 深度集成重构
- **R1**: 消除 protobuf <-> C++ struct 双重模型转换
- **R2**: 使用 bthread 替代 std::thread，实现轻量级高并发
- **R3**: 简化辅助模块，优化 YAML 配置，清理废弃代码
- **R4**: MasterStore 拆分出 WorkerStore
- **R5**: MasterHttpServiceImpl 精简

### 任务分发架构改造
- 移除 Stream 推送模式和 Worker 主动拉取（Pull）模式
- 改用 Master 通过 TaskDispatcher 主动调用 Worker 的 ExecuteTask RPC（Push 模式）
- 使用 brpc `file://` 命名服务实现自动负载均衡（Round Robin）
- WorkerRegistry 管理 `workers.list` 文件

### 状态机简化
- TaskStatus 从 7 个状态简化为 6 个（移除 LEASED，保留 PENDING/RUNNING/SUCCESS/FAILED/CANCELING/CANCELED）
- Push 模式下状态直接从 PENDING 转换为 RUNNING，无需 LEASED 中间状态

### 存储层简化
- 仅保留 MemoryStore，删除 IStore 抽象层和 SQLiteStore
- 移除事件日志和启动恢复机制

### 接口精简
- 移除 PollTask（Worker 拉取任务）
- 移除 AckTaskStart（任务开始确认）
- 新增 ExecuteTask（Master 推送任务）
- 新增 UnregisterWorker（Worker 主动注销）
- 新增 CleanupResults（结果文件清理）

### 配置方式迁移
- 从环境变量配置迁移到 YAML 配置文件
- 使用 gflags 管理配置
- 配置文件：`config/master.conf`、`config/worker.conf`（gflags 格式）
- Bellhop 默认配置：`config/bellhop_default.json`

### Redis 通知机制（实验性）
- 设计了 Redis 信号键通知机制以降低任务延迟
- 当前为实验性功能，默认关闭

### 插件化架构重构

为支持多算法扩展和第三方算法接入，进行了插件化架构重构：

**核心变更**：
- `DcpPluginApi.h`：定义纯 C ABI 接口，避免 C++ ABI 兼容性问题
- `PluginLoader`：负责扫描、加载、管理算法插件（.so 文件）
- `BellhopAdapter` 迁移为独立插件 `libbellhop_plugin.so`
- Worker 启动时加载插件并上报 `supported_algorithms` 列表

**算法路由机制**：
- Master 按算法名维护独立 Channel（`workers.{algorithm}.list`）
- brpc `file://` 命名服务自动监控文件变化，实现动态负载均衡

**接口定义**：
| 函数 | 必须/可选 | 说明 |
|------|----------|------|
| `dcp_plugin_api_version()` | 必须 | 返回 API 版本号 |
| `dcp_plugin_name()` | 必须 | 返回算法名称 |
| `dcp_plugin_compute()` | 必须 | 执行计算 |
| `dcp_plugin_free()` | 必须 | 释放内存 |
| `dcp_plugin_description()` | 可选 | 算法描述 |
| `dcp_plugin_result_extension()` | 可选 | 结果文件扩展名 |

### JobRuntime 统一管理重构

**背景**：原架构中 Job、Task、Worker 状态分散管理，职责不清。

**变更内容**：
- `JobRuntime` 统一管理 Job/Worker 运行时状态
- `MasterServiceImpl` 整合 HTTP RESTful + RPC 服务
- 移除 `MasterStore`、`WorkerStore`、`WorkerRegistry`、`TaskDispatcher` 等废弃组件
- Worker 列表文件按算法分组：`workers.{algorithm}.list`

### 状态机简化（kRef/kData）

**背景**：原状态机包含 CANCELING/CANCELED 等多个中间状态，复杂度高。

**简化后的状态机**：
```
RUNNING ──→ kFailed (失败)
         ├──→ kRef (成功，结果存文件路径)
         └──→ kData (成功，结果存原始数据)
```

**状态说明**：
| 内部状态 | 对外显示 | 含义 |
|----------|----------|------|
| kRunning | RUNNING | 执行中 |
| kFailed | FAILED | 失败 |
| kRef | SUCCESS | 成功，结果存文件 |
| kData | SUCCESS | 成功，结果存原始数据 |

---

## 当前状态

项目已完成全部 Phase 开发。核心功能稳定，插件化架构完成，代码库持续优化。

详细文档参考：
- [系统架构设计](../architecture.md)
- [用户使用指南](../user-guide.md)
- [开发者指南](../developer-guide.md)
