# DCP 分布式计算框架审查报告

> 审查日期：2026-03-15
> 更新日期：2026-04-20（标注已修复/已过时问题）
> 审查范围：dcp/src 全部核心源码（common、master、worker、algorithm 适配层）

---

## 一、整体架构评价

DCP 采用**单 Master 多 Worker** 架构，基于 bRPC 实现通信，整体分层清晰：

```
Client (HTTP/RPC) ──> MasterApp ──> MasterServiceImpl ──> JobRuntime (状态管理)
                                          │
                                    (bthread 分发)
                                          │
                                    WorkerService ──> BellhopAdapter ──> Bellhop 算法
```

**模块划分：**

| 模块 | 职责 |
|------|------|
| `common/` | 数据模型（JobModel）、抽象接口（WorkerSchedulerApi）、清理（ResultCleanup）、Proto 定义 |
| `master/` | Master 进程生命周期（MasterApp）、统一服务（MasterServiceImpl）、作业运行时（JobRuntime）、分片策略（ShardPolicy） |
| `worker/` | Worker 进程生命周期（WorkerApp）、RPC 服务（WorkerServiceImpl）、算法适配器（BellhopAdapter）、调度客户端（WorkerSchedulerClient） |
| `algorithm/` | Bellhop 声学计算算法实现 |

**做得好的方面：**

- 层次分明：common / master / worker / algorithm 四层模块化清晰
- 利用 brpc 的 RESTful 路由实现 HTTP + RPC 双协议统一
- 使用 bthread 进行异步任务分发，不阻塞主线程
- 抽象了 `WorkerSchedulerApi` 接口，便于测试 Mock
- 分片策略（ShardPolicy）支持笛卡尔积组合，较灵活
- 使用 brpc 的熔断器、健康检查、重试等高可用特性
- RAII 模式管理资源，ClosureGuard 确保 RPC 回调

---

## 二、设计层面问题

### 问题 1：算法适配层与框架强耦合（严重）

框架号称是"分布式计算框架"，但与 Bellhop 算法**强耦合**：

- `JobRuntime::CreateJob()` 硬编码 `task.algorithm = "bellhop-tl"`（`JobRuntime.cpp:124`）
- `WorkerServiceImpl` 构造函数直接接受 `BellhopAdapter*`，没有通用算法接口
- `WorkerApp` 内联创建 `BellhopAdapter` 成员，无法扩展其他算法

**影响：** 如需接入新算法（如其他声学模型或非声学计算），需修改 Worker 核心代码，违反开闭原则。

**建议：** 定义通用的 `AlgorithmAdapter` 基类接口（策略模式），Worker 通过配置或任务类型动态选择适配器：

```cpp
class AlgorithmAdapter {
public:
    virtual ~AlgorithmAdapter() = default;
    virtual RunResult Execute(const std::string& taskId, const std::string& payloadJson) = 0;
    virtual std::string GetAlgorithmName() const = 0;
};
```

### 问题 2：无任务取消通知机制（中等） — ⚠️ 已过时

> **2026-04-20 更新**：当前版本已切换为单 Job 三态模型（kRunning/kFailed/kSuccess），`CancelJob` 及 `CANCELING` 状态已移除，分片功能也已删除。本节仅保留为历史评审记录。

`CancelJob`（`JobRuntime.cpp:212-277`）将 RUNNING 任务状态标记为 `CANCELING`，但**没有实际通知 Worker 停止执行**。

`WorkerService` proto 中只有 `ExecuteTask` 一个 RPC，没有 `CancelTask`。RUNNING 的任务只能等它自然完成，无法提前终止。

**影响：** 对于耗时较长的 Bellhop 计算，取消操作形同虚设，浪费计算资源。

**建议：** 在 `scheduler.proto` 中增加 `CancelTask` RPC，Master 在 CancelJob 时主动通知 Worker 中断计算。

### 问题 3：纯内存状态，无持久化（中等）

`JobRuntime` 所有 Job/Task 状态存储在内存 `unordered_map` 中（`JobRuntime.h:237-238`）。

**影响：** Master 重启后所有作业状态**全部丢失**，客户端无法查询之前提交的作业。

**建议：** 根据项目需要，至少考虑使用 SQLite 做简单持久化，或提供可选的持久化存储后端。

### 问题 4：分片结果无聚合机制（中等） — ⚠️ 已过时

> **2026-04-20 更新**：分片功能已完全删除。当前版本一个 Job 只有一个 Task，不存在多分片结果聚合问题。本节仅保留为历史评审记录。

~~一个 Job 被分片为多个 Task 分发到 Worker 执行后，每个 Task 独立产出结果文件。但框架**没有提供结果聚合/合并逻辑**，`JobRecord.resultRef` 仅记录第一个成功 Task 的结果（`JobRuntime.cpp:458`）。~~

**影响：** 客户端需要自行关联多个分片结果，分片对客户端不透明。

**建议：** 增加 `resultRefs` 列表字段或提供结果聚合回调，使客户端能获取所有分片结果，或在 Master 端完成结果合并。

---

## 三、实现层面问题

### 问题 5：SubmitJob 异常被静默吞掉（严重） — ✅ 已修复

> **2026-04-20 更新**：当前代码中已无空 catch 块，分片逻辑也已删除。SubmitJob 的错误路径现在会正确返回错误响应（kInvalidArgument / REJECTED）。

**文件：** `MasterServiceImpl.cpp:221-222`

```cpp
} catch (const std::exception&) {
}
```

JSON 解析和分片过程中如果抛异常，异常被完全忽略，`shardPayloads` 为空后会直接用原始 `inputPayload` 作为单任务执行。

**影响：**
- 用户提交了多频率/多深度分片请求，但因解析异常退化为单任务
- 没有任何错误提示，用户完全不知道分片失败

**建议：** 至少记录日志告知分片失败原因，或在异常时将错误信息反馈给调用方。

### 问题 6：WorkerApp::Stop() 缺少 Join 调用（严重） — ✅ 已修复

> **2026-04-20 更新**：WorkerApp::Stop() 和 StandaloneApp::Stop() 均已添加 `Join()` 调用，等待所有进行中请求完成后再销毁 Server。

**文件：** `WorkerApp.cpp:176-181`

```cpp
if (m_rpcServer) {
    m_rpcServer->Stop(0);  // 0 表示不等待
    m_rpcServer.reset();   // 立即销毁
    INFOLOG("RPC server stopped");
}
```

注释说"后续统一等待"，但实际**没有调用 `m_rpcServer->Join()`**。`Stop(0)` 后直接 `reset()` 销毁 Server，正在执行中的 bthread 请求可能还在访问已销毁的 `WorkerServiceImpl` 和 `BellhopAdapter`，导致**悬空指针和崩溃**。

对比 MasterApp 的正确实现（`MasterApp.cpp:136-138`）：

```cpp
m_server->Stop(0);   // 开始停止，不设置超时
m_server->Join();    // 等待所有请求完成
m_started = false;
```

**建议：** 在 `m_rpcServer.reset()` 前必须加 `m_rpcServer->Join()`。

### 问题 7：MasterServiceImpl 析构函数可能无限等待（中等） — ✅ 已修复

> **2026-04-20 更新**：析构函数已增加超时机制（`channel_timeout_ms * 2`），超时后打印警告日志并退出，不再无限等待。

**文件：** `MasterServiceImpl.cpp:73-78`

```cpp
MasterServiceImpl::~MasterServiceImpl() {
    while (m_runningBthreads.load() > 0) {
        bthread_usleep(1000);
    }
    INFOLOG("MasterServiceImpl stopped");
}
```

如果某个 TaskRoutine 的 bthread 因为 Worker 无响应长时间阻塞（即使有 `channel_timeout_ms=120000`，也要等 2 分钟），析构函数会一直循环等待。极端情况可能无限卡死。

**建议：** 增加超时上限（如 `channel_timeout_ms * 2`），超时后强制退出并打印警告日志。

### 问题 8：BellhopAdapter 中使用裸 new 管理 ThreadPool（中等）

**文件：** `BellhopAdapter.cpp:352-364`

```cpp
ThreadPool* threadPoolPtr = nullptr;
try {
    threadPoolPtr = new ThreadPool(static_cast<size_t>(numThreads));
    iface.setThreadPool(*threadPoolPtr);
} catch (const std::exception& e) {
    delete threadPoolPtr;
    // ...
}
```

使用裸 `new/delete` 管理 ThreadPool，虽然当前代码有对应的 delete，但这种模式容易在后续修改时引入泄漏。

**建议：** 使用 `std::unique_ptr<ThreadPool>` 管理生命周期，配合 `release()` 传递所有权。

### 问题 9：TaskDispatchCtx 持有 Channel 裸指针（低）

**文件：** `MasterServiceImpl.cpp:114-119`

```cpp
struct TaskDispatchCtx {
    // ...
    brpc::Channel* channel;
    MasterServiceImpl* self;
};
```

`TaskDispatchCtx` 持有 `brpc::Channel*` 裸指针。虽然当前实现中 `MasterServiceImpl` 的析构会等待所有 bthread 结束，但设计脆弱——如果后续修改了等待逻辑，可能出现悬空指针。

**建议：** 使用 `std::shared_ptr<brpc::Channel>` 管理 Channel 生命周期。

### 问题 10：Worker endpoint 动态端口注册 TODO 未完成（低） — ✅ 已修复

> **2026-04-20 更新**：WorkerApp::Start() 已实现端口 0 场景的二次注册逻辑，启动后获取实际监听地址并重新注册到 Master。

**文件：** `WorkerApp.cpp:129-133`

```cpp
butil::EndPoint endpoint = m_rpcServer->listen_address();
m_workerEndpoint = butil::endpoint2str(endpoint).c_str();

// TODO: 更新注册信息，告知 Master 新的 endpoint
```

当 Worker 配置端口 0 时（由 OS 分配），实际监听端口与注册到 Master 的端口不一致，Master 将无法向 Worker 分发任务。

**建议：** 实现端口 0 场景下的二次注册逻辑，或禁止使用端口 0。

---

## 四、优化建议

### 优化 1：分片逻辑外提至独立函数

当前 `MasterServiceImpl::SubmitJob`（`MasterServiceImpl.cpp:145-253`）中混杂了约 80 行分片解析逻辑，与 RPC 处理职责混在一起，降低了可读性和可测试性。

**建议：** 将分片解析逻辑提取为独立函数（如 `ShardStrategyProcessor::ParseFromPayload`），使 SubmitJob 更简洁。

### 优化 2：Worker 列表文件操作效率

`AddWorkerToFile`（`JobRuntime.cpp:504-529`）每次操作先读全量文件再检查重复：

```cpp
auto endpoints = ReadWorkerEndpoints();  // 每次全量读取
if (std::find(endpoints.begin(), endpoints.end(), endpoint) != endpoints.end()) {
```

**建议：** 维护一个内存 `std::set<std::string>` 缓存 Worker 列表，避免每次操作都读文件，仅在变更时同步写回。

### 优化 3：Bellhop 多 Case 串行执行

`RunBellhopAndLoadTl`（`BellhopAdapter.cpp:309`）中多个 Case 是串行执行的：

```cpp
for (size_t caseIndex = 0; caseIndex < caseCount; ++caseIndex) {
```

**建议：** 如果一个任务包含多个 Case（bellhopCases 模式），可以考虑并行执行以提升性能。

### 优化 4：日志宏定义位置

日志宏定义（`log.h:15-37`）放在 `namespace dcp {}` 内：

```cpp
namespace dcp {
#define DBGLOG(format, ...) ...
}  // namespace dcp
```

预处理器宏不受命名空间限制，这样写只是视觉上的误导。

**建议：** 将宏定义移到命名空间外，并加 `DCP_` 前缀避免冲突（如 `DCP_INFOLOG`、`DCP_ERRLOG`）。

---

## 五、问题汇总表

| 序号 | 类别 | 严重度 | 描述 | 涉及文件 |
|------|------|--------|------|----------|
| 1 | 设计 | **严重** | 算法适配层与 Bellhop 强耦合，缺少通用算法接口抽象 | WorkerServiceImpl.h, WorkerApp.h, JobRuntime.cpp |
| 2 | 设计 | 中等 | 无任务取消通知机制，RUNNING 任务无法被中断 | scheduler.proto, JobRuntime.cpp |
| 3 | 设计 | 中等 | 纯内存状态存储，Master 重启后状态全部丢失 | JobRuntime.h |
| 4 | 设计 | 中等 | 分片 Job 无结果聚合机制 | JobRuntime.cpp |
| 5 | 实现 | **严重** | SubmitJob 中 JSON 解析异常被静默吞掉 | MasterServiceImpl.cpp:221 |
| 6 | 实现 | **严重** | WorkerApp::Stop() 缺少 Join()，可能导致崩溃 | WorkerApp.cpp:176-181 |
| 7 | 实现 | 中等 | MasterServiceImpl 析构函数可能无限等待 | MasterServiceImpl.cpp:73-78 |
| 8 | 实现 | 中等 | BellhopAdapter 使用裸 new 管理 ThreadPool | BellhopAdapter.cpp:352-364 |
| 9 | 实现 | 低 | TaskDispatchCtx 持有 Channel 裸指针 | MasterServiceImpl.h:114-120 |
| 10 | 实现 | 低 | Worker endpoint 动态端口注册 TODO 未完成 | WorkerApp.cpp:133 |

---

## 六、优先修复建议

1. **立即修复（可能导致崩溃）：** WorkerApp::Stop() 增加 Join() 调用（问题 6）
2. **立即修复（数据正确性）：** SubmitJob 异常处理增加日志或错误反馈（问题 5）
3. **短期改进：** MasterServiceImpl 析构增加超时机制（问题 7）
4. **短期改进：** BellhopAdapter 使用智能指针管理 ThreadPool（问题 8）
5. **中期规划：** 抽象算法适配器接口，解耦框架与 Bellhop（问题 1）
6. **中期规划：** 增加 CancelTask RPC 实现任务取消（问题 2）
7. **长期规划：** 引入持久化层和结果聚合机制（问题 3、4）
