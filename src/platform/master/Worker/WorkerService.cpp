#include "WorkerService.h"

#include <mutex>
#include <utility>

#include "Log/Log.h"
#include "WorkerDirectoryOwner.h"

namespace dcp {
WorkerService::WorkerService(WorkerServiceOptions options, RuntimeDb& runtimeDb)
    : m_options(std::move(options))
    , m_runtimeDb(runtimeDb)
    , m_owner(std::make_shared<WorkerDirectoryOwner>(m_options.heartbeatTimeout))
{
    if (!m_options.clockNow) {
        m_options.clockNow = []() { return std::chrono::steady_clock::now(); };
    }
}

bool WorkerService::Start()
{
    std::lock_guard<bthread::Mutex> lifecycleLock(m_lifecycleMutex);
    if (m_sweepStarted) {
        return true;
    }
    m_running.store(true, std::memory_order_release);
    if (bthread_start_background(&m_sweepBthread, nullptr, &WorkerService::ExpiryRoutine, this) != 0) {
        m_running.store(false, std::memory_order_release);
        return false;
    }
    m_sweepStarted = true;
    return true;
}

void WorkerService::Stop()
{
    std::lock_guard<bthread::Mutex> lifecycleLock(m_lifecycleMutex);
    if (!m_sweepStarted) {
        m_running.store(false, std::memory_order_release);
        return;
    }
    {
        std::lock_guard<bthread::Mutex> waitLock(m_waitMutex);
        m_running.store(false, std::memory_order_release);
    }
    m_waitCondition.notify_all();
    bthread_join(m_sweepBthread, nullptr);
    m_sweepStarted = false;
}

void WorkerService::ProjectWorker(const WorkerSession& session, std::uint64_t sequence)
{
    WorkerRuntimeRow worker{session.endpoint, sequence, session.instanceId};
    if (!m_runtimeDb.ProjectWorker(worker)) {
        WARNLOG("Worker 注册投影失败：%s", session.endpoint.c_str());
    }
}

void WorkerService::ProjectOffline(const WorkerSession& session, std::uint64_t sequence)
{
    WorkerRuntimeRow worker{session.endpoint, sequence, session.instanceId};
    if (!m_runtimeDb.ProjectOffline(worker)) {
        WARNLOG("Worker 离线投影失败：%s", session.endpoint.c_str());
    }
}

void WorkerService::NotifySessionRemoved(const WorkerSession& session) const
{
    if (m_options.sessionRemovedCallback) {
        m_options.sessionRemovedCallback(session);
    }
}

void* WorkerService::ExpiryRoutine(void* argument)
{
    auto* service = static_cast<WorkerService*>(argument);
    while (service->m_running.load(std::memory_order_acquire)) {
        service->ExpireSessions();
        std::unique_lock<bthread::Mutex> waitLock(service->m_waitMutex);
        if (!service->m_running.load(std::memory_order_acquire)) {
            break;
        }
        service->m_waitCondition.wait_for(waitLock,
                                          static_cast<int64_t>(service->m_options.expirySweepInterval.count()) * 1000);
    }
    return nullptr;
}

WorkerRegisterResult WorkerService::RegisterWorker(const std::string& endpoint, const std::string& instanceId,
                                                   std::uint32_t capacity)
{
    auto change = CommitRegistration(endpoint, instanceId, capacity);
    PublishRegistration(change);
    return change.result;
}

WorkerRegistrationChange WorkerService::CommitRegistration(const std::string& endpoint, const std::string& instanceId,
                                                           std::uint32_t capacity)
{
    std::lock_guard<bthread::Mutex> lock(m_owner->mutex);
    return m_owner->directory.RegisterWorker(endpoint, instanceId, capacity, m_options.clockNow());
}

void WorkerService::PublishRegistration(const WorkerRegistrationChange& change)
{
    if (change.projection) {
        ProjectWorker(change.projection->session, change.projection->sequence);
    }
    if (change.result.replacedSession) {
        NotifySessionRemoved(*change.result.replacedSession);
    }
}

WorkerPluginReportResult WorkerService::ApplyReleaseReport(const WorkerPluginReport& report)
{
    WorkerReportChange change;
    {
        std::lock_guard<bthread::Mutex> lock(m_owner->mutex);
        change = m_owner->directory.ApplyReleaseReport(report, m_options.clockNow());
    }
    if (change.projection &&
        !m_runtimeDb.ProjectDescriptors(
            {change.projection->session.endpoint, change.projection->sequence, change.projection->session.instanceId},
            change.projection->descriptors)) {
        WARNLOG("插件发布容量投影失败：%s", change.projection->session.endpoint.c_str());
    }
    return change.result;
}

ReserveResult WorkerService::ReserveWorker(const PluginSelection& selection, std::size_t inputBytes,
                                           std::size_t maxResultBytes)
{
    std::lock_guard<bthread::Mutex> lock(m_owner->mutex);
    auto result = m_owner->directory.ReserveWorker(selection, inputBytes, maxResultBytes, m_options.clockNow());
    if (const auto* failure = std::get_if<ReserveFailure>(&result)) {
        return *failure;
    }
    return WorkerReservation(m_owner, std::get<WorkerLease>(std::move(result)));
}

std::vector<PluginDescriptor> WorkerService::ListPluginDescriptors() const
{
    std::lock_guard<bthread::Mutex> lock(m_owner->mutex);
    return m_owner->directory.ListPluginDescriptors(m_options.clockNow());
}

bool WorkerService::InvalidateSession(const WorkerDispatchTarget& target)
{
    std::optional<WorkerProjection> removed;
    {
        std::lock_guard<bthread::Mutex> lock(m_owner->mutex);
        removed = m_owner->directory.InvalidateSession(target);
    }
    if (removed) {
        ProjectOffline(removed->session, removed->sequence);
        NotifySessionRemoved(removed->session);
    }
    return removed.has_value();
}

std::size_t WorkerService::ExpireSessions()
{
    std::vector<WorkerProjection> removed;
    {
        std::lock_guard<bthread::Mutex> lock(m_owner->mutex);
        removed = m_owner->directory.ExpireSessions(m_options.clockNow());
    }
    for (const auto& entry : removed) {
        ProjectOffline(entry.session, entry.sequence);
        NotifySessionRemoved(entry.session);
    }
    return removed.size();
}

bool WorkerService::TouchWorker(const WorkerSession& session)
{
    std::lock_guard<bthread::Mutex> lock(m_owner->mutex);
    return m_owner->directory.TouchWorker(session, m_options.clockNow());
}

std::size_t WorkerService::WorkerCount() const
{
    std::lock_guard<bthread::Mutex> lock(m_owner->mutex);
    return m_owner->directory.WorkerCount();
}

bool WorkerService::HasWorker(const std::string& endpoint) const
{
    std::lock_guard<bthread::Mutex> lock(m_owner->mutex);
    return m_owner->directory.HasWorker(endpoint);
}

}  // namespace dcp
