#include "WorkerService.h"

#include <mutex>
#include <utility>

#include "Log/Log.h"
#include "WorkerDirectoryOwner.h"

namespace dcp {
WorkerService::WorkerService(WorkerServiceOptions options, RuntimeDb& runtimeDb)
    : m_options(std::move(options)),
      m_runtimeDb(runtimeDb),
      m_owner(std::make_shared<WorkerDirectoryOwner>(m_options.heartbeatTimeout))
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
    WorkerRuntimeRow worker{session.endpoint, sequence};
    if (!m_runtimeDb.ProjectWorker(worker)) {
        WARNLOG("Worker 注册投影失败：%s", session.endpoint.c_str());
    }
}

void WorkerService::ProjectPlugins(const WorkerSession& session, std::uint64_t sequence,
                                   const std::vector<PluginInfo>& plugins)
{
    std::vector<PluginRuntimeRow> rows;
    rows.reserve(plugins.size());
    for (const auto& plugin : plugins) {
        rows.push_back({plugin.key.type, plugin.key.subtype, plugin.key.id, plugin.name});
    }

    if (!m_runtimeDb.ProjectPlugins({session.endpoint, sequence}, rows)) {
        WARNLOG("Worker Plugin 逻辑投影失败：%s", session.endpoint.c_str());
    }
}

void WorkerService::ProjectOffline(const WorkerSession& session, std::uint64_t sequence)
{
    WorkerRuntimeRow worker{session.endpoint, sequence};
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

WorkerRegisterResult WorkerService::RegisterWorkerV2(const std::string& endpoint, const std::string& instanceId,
                                                     std::uint32_t capacity)
{
    WorkerRegistrationChange change;
    {
        std::lock_guard<bthread::Mutex> lock(m_owner->mutex);
        change = m_owner->directory.RegisterWorkerV2(endpoint, instanceId, capacity, m_options.clockNow());
    }
    if (change.projection) {
        ProjectWorker(change.projection->session, change.projection->sequence);
    }
    // 实例替换：旧会话已从目录消失，锁外通知装配层按旧身份清理客户端缓存
    if (change.result.replacedSession.has_value()) {
        NotifySessionRemoved(*change.result.replacedSession);
    }
    return change.result;
}

WorkerPluginReportResult WorkerService::ApplyPluginReport(const WorkerPluginReport& report)
{
    WorkerReportChange change;
    {
        std::lock_guard<bthread::Mutex> lock(m_owner->mutex);
        change = m_owner->directory.ApplyPluginReport(report, m_options.clockNow());
    }
    if (change.projection) {
        ProjectPlugins(change.projection->session, change.projection->sequence, change.projection->plugins);
    }
    return change.result;
}

ReserveResult WorkerService::ReserveWorker(const execution_contract::RouteKey& routeKey)
{
    std::lock_guard<bthread::Mutex> lock(m_owner->mutex);
    auto result = m_owner->directory.ReserveWorker(routeKey, m_options.clockNow());
    if (const auto* failure = std::get_if<ReserveFailure>(&result)) {
        return *failure;
    }
    auto lease = std::get<WorkerLease>(std::move(result));
    return WorkerReservation(m_owner, std::move(lease));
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

ModelLookupResult WorkerService::ResolveModel(std::int64_t pluginId) const
{
    std::lock_guard<bthread::Mutex> lock(m_owner->mutex);
    return m_owner->directory.ResolveModel(pluginId, m_options.clockNow());
}

std::vector<PluginInfo> WorkerService::ListPlugins() const
{
    std::lock_guard<bthread::Mutex> lock(m_owner->mutex);
    return m_owner->directory.ListPlugins(m_options.clockNow());
}
}  // namespace dcp
