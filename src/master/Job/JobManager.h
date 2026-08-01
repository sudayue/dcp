/**
 * @file JobManager.h
 * @brief Master Job 生命周期编排
 */

#ifndef DCP_MASTER_JOB_JOB_MANAGER_H
#define DCP_MASTER_JOB_JOB_MANAGER_H

#include <atomic>
#include <chrono>
#include <cstddef>
#include <functional>
#include <optional>
#include <string>

#include <bthread/bthread.h>
#include <bthread/condition_variable.h>
#include <bthread/mutex.h>

#include "JobRegistry.h"
#include "Worker/WorkerService.h"
#include "Worker/WorkerTaskClient.h"

namespace dcp {

/** @brief 创建异步 Job 的结果 */
struct RouteJobStartResult
{
    dcp::v1::OperationCode code = dcp::v1::OPERATION_CODE_INTERNAL_ERROR;
    std::string message;
    std::string jobId;
};

using MasterJobRecord = JobRecord;
using JobIdGenerator = std::function<std::string()>;

/** @brief 编排 Job 创建、固定 Worker 分发、状态刷新与失效收敛 */
class JobManager
{
public:
    /**
     * @brief 构造 Job 管理器
     * @param jobRegistry Job 投影注册表
     * @param workerService Worker 状态权威
     * @param taskClient Worker 任务 RPC 客户端
     * @param sweepInterval 周期维护间隔
     * @param refreshStaleThreshold 查询触发主动刷新的陈旧阈值
     * @param jobIdGenerator 可选 Job ID 生成器
     */
    JobManager(JobRegistry& jobRegistry, WorkerService& workerService, WorkerTaskClient& taskClient,
               std::chrono::milliseconds sweepInterval = std::chrono::milliseconds(1000),
               std::chrono::milliseconds refreshStaleThreshold = std::chrono::milliseconds(2000),
               JobIdGenerator jobIdGenerator = {});

    /** @brief 停止后台扫描并释放管理器 */
    ~JobManager();

    JobManager(const JobManager&) = delete;
    JobManager& operator=(const JobManager&) = delete;

    /** @brief 创建异步 Job，并在分发前写入固定 Worker 绑定 */
    RouteJobStartResult StartJob(const std::string& routeKey, const std::string& payloadJson);

    /** @brief 查询 Job 投影；陈旧非终态记录会尝试从固定 Worker 刷新 */
    std::optional<MasterJobRecord> GetJob(const std::string& jobId);

    /** @brief 返回当前 Job 投影数量 */
    std::size_t JobCount() const;

    /** @brief 校验事件来源 Worker 并应用状态事件 */
    JobEventApplyResult ApplyEvent(const dcp::v1::ReportJobEventRequest& request);

    /** @brief 将绑定指定 Worker 会话的非终态 Job 标记失败 */
    void FailJobsForWorker(const std::string& endpoint, const std::string& workerInstanceId,
                           const std::string& errorMessage);

    /** @brief 扫描非终态 Job 的绑定 Worker，并批量收敛失效会话 */
    void SweepUnavailableWorkers();

    /** @brief 幂等启动 Worker 可用性后台扫描 */
    bool Start();

    /** @brief 幂等停止 Worker 可用性后台扫描 */
    void Stop();

private:
    /** @brief 有限次生成 Job ID，直到成功创建固定 Worker 绑定记录 */
    std::optional<std::string> CreatePendingJob(const WorkerDispatchTarget& target, const std::string& routeKey);

    /** @brief 有限次生成 Job ID，直到成功创建无 Worker 绑定的失败记录 */
    std::optional<std::string> CreateFailedJob(const std::string& routeKey, const std::string& errorMessage);

    /**
     * @brief 仅在 Worker 明确报告实例不匹配时收敛目标 Session
     * @param failureReason Worker 调用的结构化失败原因
     * @param target 本次调用固定绑定的 Worker Session
     */
    void InvalidateOnInstanceMismatch(WorkerCallFailureReason failureReason, const WorkerDispatchTarget& target);

    static bool IsTerminal(dcp::v1::JobState state);
    static void* SweepRoutine(void* argument);

    JobRegistry& m_jobRegistry;
    WorkerService& m_workerService;
    WorkerTaskClient& m_taskClient;
    std::chrono::milliseconds m_sweepInterval;
    std::chrono::milliseconds m_refreshStaleThreshold;
    JobIdGenerator m_jobIdGenerator;

    std::atomic<bool> m_running{false};
    bool m_sweepStarted = false;
    bthread_t m_sweepBthread{};
    bthread::Mutex m_lifecycleMutex;
    bthread::Mutex m_waitMutex;
    bthread::ConditionVariable m_waitCondition;
};

}  // namespace dcp

#endif  // DCP_MASTER_JOB_JOB_MANAGER_H
