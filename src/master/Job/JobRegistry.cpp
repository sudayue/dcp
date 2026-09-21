/** @brief Master Job 表的同步所有者 */
#include "JobRegistry.h"

#include <mutex>
#include <utility>

namespace dcp {
JobRegistry::JobRegistry() : JobRegistry(JobRegistryOptions{}) {}
JobRegistry::JobRegistry(JobRegistryOptions options)
    : m_clockNow(options.clockNow ? std::move(options.clockNow)
                                  : JobRegistryClockNow([] { return std::chrono::steady_clock::now(); })),
      m_table(options)
{
}

bool JobRegistry::CreatePendingJob(const std::string& jobId, const std::string& routeKey)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_table.CreatePendingJob(jobId, routeKey, m_clockNow());
}

bool JobRegistry::RemovePendingJob(const std::string& jobId)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_table.RemovePendingJob(jobId);
}

bool JobRegistry::MarkRunning(const std::string& jobId)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_table.MarkRunning(jobId, m_clockNow());
}

bool JobRegistry::CompleteJob(const std::string& jobId, const execution_contract::ExecutionOutcome& outcome)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_table.CompleteJob(jobId, outcome, m_clockNow());
}

bool JobRegistry::FailPendingJob(const std::string& jobId, const std::string& errorMessage)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_table.FailPendingJob(jobId, errorMessage, m_clockNow());
}

std::optional<JobRecord> JobRegistry::FindJob(const std::string& jobId) const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_table.FindJob(jobId);
}

std::size_t JobRegistry::JobCount() const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_table.JobCount();
}

std::size_t JobRegistry::CleanupTerminalJobs()
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_table.CleanupTerminalJobs(m_clockNow());
}

std::size_t JobRegistry::TotalResultBytes() const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_table.TotalResultBytes();
}

std::size_t JobRegistry::TotalErrorBytes() const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_table.TotalErrorBytes();
}

}  // namespace dcp
