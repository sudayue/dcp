/**
 * @file JobTable.h
 * @brief Master 异步 Job 状态与结果预算注册表
 */

#ifndef DCP_MASTER_JOB_JOB_TABLE_H
#define DCP_MASTER_JOB_JOB_TABLE_H

#include <chrono>
#include <cstddef>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>

#include "JobTypes.h"

namespace dcp {

using JobTimePoint = std::chrono::steady_clock::time_point;

/** @brief Job 终态保留与结果存储预算 */
struct JobTableOptions
{
    std::chrono::milliseconds terminalRetention{3600000};
    std::size_t maxTerminalJobs = 10000;
    std::size_t maxResultBytesPerJob = 8 * 1024 * 1024;
    std::size_t maxTotalResultBytes = 256 * 1024 * 1024;
    std::size_t cleanupBatchSize = 256;
};

/** @brief 维护 Master 本地异步 Job 生命周期 */
class JobTable
{
public:
    JobTable();
    explicit JobTable(JobTableOptions options);

    bool CreatePendingJob(const std::string& jobId, const std::string& routeKey, JobTimePoint now);
    bool RemovePendingJob(const std::string& jobId);
    bool MarkRunning(const std::string& jobId, JobTimePoint now);
    bool CompleteJob(const std::string& jobId, const execution_contract::ExecutionOutcome& outcome, JobTimePoint now);
    /** @brief 将 Pending 作业标记为派发失败；其他状态保持不变 */
    bool FailPendingJob(const std::string& jobId, const std::string& errorMessage, JobTimePoint now);
    std::optional<JobRecord> FindJob(const std::string& jobId) const;
    std::size_t JobCount() const;
    std::size_t CleanupTerminalJobs(JobTimePoint now);
    std::size_t TotalResultBytes() const;

private:
    using TerminalIndexKey = std::pair<std::chrono::steady_clock::time_point, std::string>;

    static bool IsTerminal(JobState state);
    void FailRecord(JobRecord* record, const std::string& errorMessage, JobTimePoint now);
    void MarkTerminal(JobRecord* record, JobTimePoint now);
    bool StoreResult(JobRecord* record, const std::string& resultJson);
    bool ReclaimResultBudget(std::size_t requiredAdditionalBytes, const std::string& excludedJobId);
    void ClearResult(JobRecord* record);
    void RemoveJob(const std::string& jobId);

    JobTableOptions m_options;
    std::unordered_map<std::string, JobRecord> m_jobs;
    std::set<TerminalIndexKey> m_terminalJobs;
    std::size_t m_totalResultBytes = 0;
};

}  // namespace dcp

#endif  // DCP_MASTER_JOB_JOB_TABLE_H
