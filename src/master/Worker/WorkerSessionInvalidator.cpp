/**
 * @file WorkerSessionInvalidator.cpp
 * @brief Worker 会话失效编排实现
 */

#include "WorkerSessionInvalidator.h"

#include <vector>

#include "Job/JobRegistry.h"
#include "WorkerDirectory.h"

namespace dcp {

WorkerSessionInvalidator::WorkerSessionInvalidator(WorkerDirectory& directory, JobRegistry& registry)
    : m_directory(directory), m_registry(registry)
{
}

bool WorkerSessionInvalidator::Invalidate(const WorkerDispatchTarget& target, const std::string& errorMessage)
{
    const bool removed = m_directory.InvalidateWorkerSession(target);
    m_registry.FailJobsForWorker(target.endpoint, target.workerInstanceId, errorMessage);
    return removed;
}

std::size_t WorkerSessionInvalidator::ExpireSessions()
{
    const std::vector<WorkerSession> expiredSessions = m_directory.RemoveExpiredWorkers();
    WorkerSessionSet sessionSet;
    for (const auto& session : expiredSessions) {
        sessionSet.insert(session);
    }
    m_registry.FailJobsForWorkers(sessionSet, "绑定 Worker 快照已过期");
    return expiredSessions.size();
}

}  // namespace dcp
