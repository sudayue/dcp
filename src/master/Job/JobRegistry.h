/**
 * @file JobRegistry.h
 * @brief Master Job 投影与并发不变量
 */

#ifndef DCP_MASTER_JOB_JOB_REGISTRY_H
#define DCP_MASTER_JOB_JOB_REGISTRY_H

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include <bthread/mutex.h>
#include <google/protobuf/struct.pb.h>

#include "Worker/WorkerExecutionPort.h"
#include "Worker/WorkerSession.h"
#include "worker_control.pb.h"

namespace dcp {

/** @brief Master 保存的外部 Job 状态投影 */
struct JobRecord
{
    std::string jobId;
    std::string routeKey;
    std::string workerEndpoint;
    std::string workerInstanceId;
    dcp::v1::JobState state = dcp::v1::JOB_STATE_PENDING;
    std::uint32_t progressPercent = 0;
    google::protobuf::Struct result;
    std::string errorMessage;
    std::uint64_t acceptedEventRevision = 0;
    std::chrono::steady_clock::time_point updatedAt;
};

/** @brief Worker JobEvent 应用结果 */
struct JobEventApplyResult
{
    dcp::v1::OperationCode code = dcp::v1::OPERATION_CODE_INTERNAL_ERROR;
    std::string message;
    std::uint64_t acceptedRevision = 0;
};

/** @brief 在单一临界区维护 Job 绑定、状态、progress 和 event revision */
class JobRegistry
{
public:
    /** @brief 创建与固定 Worker 绑定的 PENDING Job */
    bool CreatePendingJob(const JobRecord& record);

    /** @brief 创建不带 Worker 绑定的 FAILED Job */
    bool CreateFailedJob(const std::string& jobId, const std::string& routeKey, const std::string& errorMessage);

    /** @brief 返回 Job 投影副本 */
    std::optional<JobRecord> FindJob(const std::string& jobId) const;

    /** @brief 按固定顺序校验并原子应用 Worker 事件 */
    JobEventApplyResult ApplyWorkerEvent(const dcp::v1::ReportJobEventRequest& request, bool workerAvailable);

    /** @brief 将主动拉取的 Worker 快照应用到非终态 Job */
    bool ApplyWorkerRefresh(const std::string& jobId, const WorkerDispatchTarget& worker,
                            const RefreshTaskResult& refreshResult);

    /** @brief 在分发失败时结束尚未终态的 Job */
    bool ApplyDispatchFailure(const std::string& jobId, const std::string& errorMessage);

    /** @brief 结束绑定单个 Worker 会话的所有非终态 Job */
    std::size_t FailJobsForWorker(const std::string& endpoint, const std::string& workerInstanceId,
                                  const std::string& errorMessage);

    /** @brief 列出非终态 Job 绑定的唯一 Worker 会话 */
    WorkerSessionSet ListActiveWorkerSessions() const;

    /** @brief 一次扫描结束绑定失效 Worker 会话的 Job */
    std::size_t FailJobsForWorkers(const WorkerSessionSet& unavailableWorkers, const std::string& errorMessage);

    /** @brief 列出全部非终态 Job 副本 */
    std::vector<JobRecord> ListActiveJobs() const;

    /** @brief 返回当前 Job 投影总数 */
    std::size_t JobCount() const;

private:
    static bool IsTerminal(dcp::v1::JobState state);
    static bool IsValidTransition(dcp::v1::JobState currentState, dcp::v1::JobState nextState);
    static void FailRecord(JobRecord* record, const std::string& errorMessage);

    mutable bthread::Mutex m_mutex;
    std::unordered_map<std::string, JobRecord> m_jobs;
};

}  // namespace dcp

#endif  // DCP_MASTER_JOB_JOB_REGISTRY_H
