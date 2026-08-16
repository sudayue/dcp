/**
 * @file JobService.h
 * @brief Master Job 生命周期编排
 */

#ifndef DCP_MASTER_JOB_JOB_SERVICE_H
#define DCP_MASTER_JOB_JOB_SERVICE_H

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

#include <bthread/bthread.h>
#include <bthread/condition_variable.h>
#include <bthread/mutex.h>

#include "JobRegistry.h"
#include "Worker/WorkerService.h"

namespace dcp {

/** @brief 创建异步 Job 的结果 */
struct RouteJobStartResult
{
    JobEventCode code = JobEventCode::kInternalError;
    std::string message;
    std::string jobId;
};

using MasterJobRecord = JobRecord;
using JobIdGenerator = std::function<std::string()>;

// ==================== D5 对账队列类型 ====================

/** @brief 对账项生命周期阶段 */
enum class ReconcilePhase
{
    kFirstCallInFlight,
    kWaiting,
    kReconcileCallInFlight,
};

/** @brief 单个 Job 的对账状态 */
struct ReconcileItem
{
    std::string jobId;
    WorkerDispatchTarget target;
    StartTaskCommand command;
    ReconcilePhase phase = ReconcilePhase::kFirstCallInFlight;
    std::uint32_t reconcileAttempts = 0;
    std::chrono::steady_clock::time_point nextAttemptAt;
};

/** @brief JobService 配置选项 */
struct JobServiceOptions
{
    std::chrono::milliseconds sweepInterval{1000};
    std::chrono::milliseconds refreshStaleThreshold{2000};
    std::size_t maxReconcileSlots = 1024;
    std::chrono::milliseconds reconcileInitialBackoff{500};
    std::uint32_t reconcileBackoffMultiplier = 2;
    std::chrono::milliseconds reconcileMaxBackoff{4000};
};

/** @brief 编排 Job 创建、固定 Worker 分发、状态刷新与失效收敛 */
class JobService
{
public:
    /**
     * @brief 构造 Job 服务
     * @param jobRegistry Job 投影注册表
     * @param workerService Worker 状态权威
     * @param executionPort 执行端口（StartTask/Calculate/GetTask 回调）
     * @param options 配置选项
     * @param jobIdGenerator 可选 Job ID 生成器
     * @throws std::invalid_argument 当执行端口任一回调为空或选项非法时
     */
    JobService(JobRegistry& jobRegistry, WorkerService& workerService, JobExecutionPort executionPort,
               JobServiceOptions options = {}, JobIdGenerator jobIdGenerator = {});

    /**
     * @brief 兼容旧签名（sweepInterval + refreshStaleThreshold）
     */
    JobService(JobRegistry& jobRegistry, WorkerService& workerService, JobExecutionPort executionPort,
               std::chrono::milliseconds sweepInterval,
               std::chrono::milliseconds refreshStaleThreshold = std::chrono::milliseconds(2000),
               JobIdGenerator jobIdGenerator = {});

    /** @brief 停止后台扫描并释放服务 */
    ~JobService();

    JobService(const JobService&) = delete;
    JobService& operator=(const JobService&) = delete;

    /** @brief 创建异步 Job，并在分发前写入固定 Worker 绑定 */
    RouteJobStartResult StartJob(const std::string& routeKey, const std::string& payloadJson);

    /** @brief 同步计算入口，委托唯一执行实现 Run */
    CalculateResult Calculate(const std::string& routeKey, const std::string& payloadJson);

    /** @brief 唯一计算实现：校验→原子预留 Worker→执行→条件失效收敛 */
    CalculateResult Run(const std::string& routeKey, const std::string& payloadJson);

    /** @brief 查询 Job 投影；陈旧非终态记录会尝试从固定 Worker 刷新 */
    std::optional<MasterJobRecord> GetJob(const std::string& jobId);

    /** @brief 返回当前 Job 投影数量 */
    std::size_t JobCount() const;

    /** @brief 校验事件来源 Worker 并应用状态事件 */
    JobEventApplyResult ApplyEvent(const WorkerJobEvent& event);

    /** @brief 将绑定指定 Worker 会话的非终态 Job 标记失败 */
    void FailJobsForWorker(const std::string& endpoint, const std::string& workerInstanceId,
                           const std::string& errorMessage);

    /** @brief 幂等启动后台扫描与对账线程 */
    bool Start();

    /** @brief 幂等停止后台线程，拒绝新 StartJob */
    void Stop();

    /** @brief 返回当前对账项数量（测试/监控用） */
    std::size_t ReconcileItemCount() const;

private:
    /** @brief 后台线程生命周期，由 m_lifecycleMutex 串行化 */
    enum class LifecycleState
    {
        kStopped,
        kStarting,
        kRunning,
        kStopping,
    };

    std::optional<std::string> CreateFailedJob(const std::string& routeKey, const std::string& errorMessage);
    void InvalidateOnInstanceMismatch(WorkerCallStatus status, const WorkerDispatchTarget& target);

    /** @brief 调用 StartTask 并将所有异常保守收敛为 kIndeterminate */
    StartTaskResult CallStartNoThrow(const WorkerDispatchTarget& target, const StartTaskCommand& command,
                                     std::string_view operation) const;

    /** @brief 调用 Calculate 并将所有异常收敛为 kInternal */
    CalculateResult CallCalculateNoThrow(const WorkerDispatchTarget& target, const CalculateCommand& command) const;

    /** @brief 调用 GetTask 并将所有异常收敛为 kInternal */
    QueryTaskResult CallGetNoThrow(const WorkerDispatchTarget& target, const QueryTaskCommand& command) const;

    /** @brief 处理首次/对账 StartTask 返回结果 */
    void HandleStartResult(const std::string& jobId, const WorkerDispatchTarget& target, const StartTaskResult& result);

    /** @brief 删除指定 jobId 的对账项（如存在） */
    void RemoveReconcileItem(const std::string& jobId);

    /** @brief 删除绑定指定 target 的全部对账项 */
    void RemoveReconcileItemsForTarget(const WorkerDispatchTarget& target);

    /** @brief 计算第 attempts 次对账的退避时间 */
    std::chrono::milliseconds ComputeBackoff(std::uint32_t attempts) const;

    /** @brief 清理达到保留期限的终态 Job；Worker TTL 由 WorkerService 独立维护 */
    void SweepJobs();

    static bool IsTerminal(JobState state);
    static void* SweepRoutine(void* argument);
    static void* ReconcileRoutine(void* argument);

    JobRegistry& m_jobRegistry;
    WorkerService& m_workerService;
    JobExecutionPort m_executionPort;
    JobServiceOptions m_options;
    JobIdGenerator m_jobIdGenerator;

    std::atomic<bool> m_running{false};
    bool m_accepting = false;
    LifecycleState m_lifecycleState = LifecycleState::kStopped;
    bthread_t m_sweepBthread{};
    bthread_t m_reconcileBthread{};
    bthread::Mutex m_lifecycleMutex;
    bthread::ConditionVariable m_lifecycleCondition;
    bthread::Mutex m_waitMutex;
    bthread::ConditionVariable m_waitCondition;

    mutable bthread::Mutex m_reconcileMutex;
    bthread::ConditionVariable m_reconcileCondition;
    std::unordered_map<std::string, ReconcileItem> m_reconcileItems;
};

}  // namespace dcp

#endif  // DCP_MASTER_JOB_SERVICE_H
