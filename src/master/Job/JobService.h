/**
 * @file JobService.h
 * @brief Master 同步与异步 Job 执行编排
 */

#ifndef DCP_MASTER_JOB_JOB_SERVICE_H
#define DCP_MASTER_JOB_JOB_SERVICE_H

#include <atomic>
#include <chrono>
#include <cstddef>
#include <functional>
#include <optional>
#include <string>

#include <bthread/bthread.h>
#include <bthread/condition_variable.h>
#include <bthread/mutex.h>

#include "JobExecutor.h"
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

/** @brief JobService 配置选项 */
struct JobServiceOptions
{
    std::chrono::milliseconds sweepInterval{1000};
    JobExecutorOptions executor;
};

/** @brief 编排同步 Run、异步有界执行、状态投影与终态清理 */
class JobService
{
public:
    JobService(JobRegistry& jobRegistry, WorkerService& workerService, JobExecutionPort executionPort,
               JobServiceOptions options = {}, JobIdGenerator jobIdGenerator = {});
    ~JobService();

    JobService(const JobService&) = delete;
    JobService& operator=(const JobService&) = delete;

    /** @brief 创建 Pending Job 并尝试提交到有界执行器 */
    RouteJobStartResult StartJob(const std::string& routeKey, const std::string& payloadJson);

    /** @brief 同步计算入口，委托唯一执行实现 Run */
    CalculateResult Calculate(const std::string& routeKey, const std::string& payloadJson);

    /** @brief 唯一计算实现：校验→原子预留 Worker→单次执行→条件失效收敛 */
    CalculateResult Run(const std::string& routeKey, const std::string& payloadJson);

    /** @brief 查询 Master 本地 Job 投影 */
    std::optional<MasterJobRecord> GetJob(const std::string& jobId);

    /** @brief 返回当前 Job 投影数量 */
    std::size_t JobCount() const;

    /** @brief 迁移窗口内校验并应用旧 Worker JobEvent */
    JobEventApplyResult ApplyEvent(const WorkerJobEvent& event);

    /** @brief 将绑定指定旧 Worker 会话的非终态 Job 标记失败 */
    void FailJobsForWorker(const std::string& endpoint, const std::string& workerInstanceId,
                           const std::string& errorMessage);

    /** @brief 幂等启动终态清理线程与有界 JobExecutor */
    bool Start();

    /** @brief 拒绝新任务，取消排队任务，等待运行任务并停止清理线程 */
    void Stop();

private:
    enum class LifecycleState
    {
        kStopped,
        kStarting,
        kRunning,
        kStopping,
    };

    /** @brief 执行已受理异步 Job，并将 Run 结果写入终态 */
    void ExecuteAsync(const std::string& jobId, const std::string& routeKey, const std::string& payloadJson);
    /** @brief 调用 Calculate port 并隔离所有异常 */
    CalculateResult CallCalculateNoThrow(const WorkerDispatchTarget& target, const CalculateCommand& command) const;
    /** @brief 清理达到保留期限或预算的终态 Job */
    void SweepJobs();
    static void* SweepRoutine(void* argument);

    JobRegistry& m_jobRegistry;
    WorkerService& m_workerService;
    JobExecutionPort m_executionPort;
    JobServiceOptions m_options;
    JobIdGenerator m_jobIdGenerator;
    JobExecutor m_executor;

    std::atomic<bool> m_running{false};
    std::atomic<bool> m_accepting{false};
    LifecycleState m_lifecycleState = LifecycleState::kStopped;
    bthread_t m_sweepBthread{};
    bthread::Mutex m_lifecycleMutex;
    bthread::ConditionVariable m_lifecycleCondition;
    bthread::Mutex m_waitMutex;
    bthread::ConditionVariable m_waitCondition;
};

}  // namespace dcp

#endif  // DCP_MASTER_JOB_JOB_SERVICE_H
