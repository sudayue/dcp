/**
 * @file JobRegistry.h
 * @brief Master 异步 Job 状态与结果预算注册表
 */

#ifndef DCP_MASTER_JOB_JOB_REGISTRY_H
#define DCP_MASTER_JOB_JOB_REGISTRY_H

#include <chrono>
#include <cstddef>
#include <functional>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>

#include <bthread/mutex.h>

#include "JobTypes.h"

namespace dcp {

using JobRegistryClockNow = std::function<std::chrono::steady_clock::time_point()>;

/** @brief Job 终态保留与结果存储预算 */
struct JobRegistryOptions
{
    std::chrono::milliseconds terminalRetention{3600000};
    std::size_t maxTerminalJobs = 10000;
    std::size_t maxResultBytesPerJob = 8 * 1024 * 1024;
    std::size_t maxTotalResultBytes = 256 * 1024 * 1024;
    std::size_t cleanupBatchSize = 256;
    JobRegistryClockNow clockNow = []() { return std::chrono::steady_clock::now(); };
};

/** @brief 线程安全维护 Master 本地异步 Job 生命周期 */
class JobRegistry
{
public:
    JobRegistry();
    explicit JobRegistry(JobRegistryOptions options);

    bool CreatePendingJob(const std::string& jobId, const std::string& routeKey);
    bool RemovePendingJob(const std::string& jobId);
    bool MarkRunning(const std::string& jobId);
    bool CompleteJob(const std::string& jobId, bool succeeded, const std::string& resultJson,
                     const std::string& message);
    bool ApplyDispatchFailureIfPending(const std::string& jobId, const std::string& errorMessage);
    std::optional<JobRecord> FindJob(const std::string& jobId) const;
    std::size_t JobCount() const;
    std::size_t CleanupTerminalJobs();
    std::size_t TotalResultBytes() const;

private:
    using TerminalIndexKey = std::pair<std::chrono::steady_clock::time_point, std::string>;

    static bool IsTerminal(JobState state);
    void FailRecord(JobRecord* record, const std::string& errorMessage);
    void MarkTerminalLocked(JobRecord* record);
    bool StoreResultLocked(JobRecord* record, const std::string& resultJson);
    bool ReclaimResultBudgetLocked(std::size_t requiredAdditionalBytes, const std::string& excludedJobId);
    void ClearResultLocked(JobRecord* record);
    void RemoveJobLocked(const std::string& jobId);

    mutable bthread::Mutex m_mutex;
    JobRegistryOptions m_options;
    std::unordered_map<std::string, JobRecord> m_jobs;
    std::set<TerminalIndexKey> m_terminalJobs;
    std::size_t m_totalResultBytes = 0;
};

}  // namespace dcp

#endif  // DCP_MASTER_JOB_JOB_REGISTRY_H
