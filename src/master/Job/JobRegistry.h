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

#include "JobTable.h"

namespace dcp {

using JobRegistryClockNow = std::function<std::chrono::steady_clock::time_point()>;

/** @brief 外围时钟与业务保留预算配置 */
struct JobRegistryOptions : JobTableOptions
{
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
    bool CompleteJob(const std::string& jobId, const execution_contract::ExecutionOutcome& outcome);
    /** @brief 将 Pending 作业标记为派发失败；其他状态保持不变 */
    bool FailPendingJob(const std::string& jobId, const std::string& errorMessage);
    std::optional<JobRecord> FindJob(const std::string& jobId) const;
    std::size_t JobCount() const;
    std::size_t CleanupTerminalJobs();
    std::size_t TotalResultBytes() const;

private:
    mutable bthread::Mutex m_mutex;
    JobRegistryClockNow m_clockNow;
    JobTable m_table;
};

}  // namespace dcp

#endif  // DCP_MASTER_JOB_JOB_REGISTRY_H
