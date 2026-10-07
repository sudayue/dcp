#include "WorkerService.h"

#include <condition_variable>
#include <exception>
#include <mutex>
#include <thread>
#include <utility>

#include "Log/Log.h"
#include "WorkerDirectoryOwner.h"

namespace dcp {
/** @brief 一个合并标记和一个在途快照，SQLite 操作始终位于业务调用线程之外。 */
struct WorkerService::Projection
{
    Projection(std::shared_ptr<WorkerDirectoryOwner> owner, RuntimeDb& database)
        : m_owner(std::move(owner))
        , m_database(database)
    {
        Start();
    }
    void Start()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_thread.joinable()) {
            return;
        }
        m_stopping = false;
        m_dirty = true;
        m_thread = std::thread([this] { Run(); });
    }
    void Stop()
    {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_stopping = true;
            m_condition.notify_all();
        }
        if (m_thread.joinable()) {
            m_thread.join();
        }
    }
    ~Projection() { Stop(); }
    void Changed()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_dirty = true;
        m_condition.notify_all();
    }
    bool Wait(std::chrono::milliseconds timeout) const
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        return m_condition.wait_for(lock, timeout, [this] { return !m_dirty && !m_active; });
    }
    void Run()
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        while (true) {
            m_condition.wait_for(lock, std::chrono::seconds(1), [this] { return m_stopping || m_dirty; });
            if (m_stopping) {
                return;
            }
            m_dirty = false;
            m_active = true;
            lock.unlock();
            bool succeeded = false;
            try {
                std::vector<WorkerProjection> snapshot;
                {
                    std::lock_guard<bthread::Mutex> directoryLock(m_owner->mutex);
                    snapshot = m_owner->directory.CaptureProjection();
                }
                succeeded = m_database.ReconcileWorkers(snapshot);
            } catch (const std::exception& error) {
                WARNLOG("Worker 运维对账异常：%s", error.what());
            } catch (...) {
                WARNLOG("Worker 运维对账发生未知异常");
            }
            lock.lock();
            m_active = false;
            m_dirty = m_dirty || !succeeded;
            m_condition.notify_all();
            if (!succeeded) {
                // 合并期间的新变化；停止可立即打断重试退避。
                m_condition.wait_for(lock, std::chrono::milliseconds(100), [this] { return m_stopping; });
            }
        }
    }
    std::shared_ptr<WorkerDirectoryOwner> m_owner;
    RuntimeDb& m_database;
    mutable std::mutex m_mutex;
    mutable std::condition_variable m_condition;
    std::thread m_thread;
    bool m_stopping = false;
    bool m_dirty = false;
    bool m_active = false;
};

WorkerService::WorkerService(WorkerServiceOptions options, RuntimeDb& runtimeDb)
    : m_options(std::move(options))
    , m_runtimeDb(runtimeDb)
    , m_owner(std::make_shared<WorkerDirectoryOwner>(m_options.heartbeatTimeout))
{
    if (!m_options.clockNow) {
        m_options.clockNow = []() { return std::chrono::steady_clock::now(); };
    }
    m_projection = std::make_unique<Projection>(m_owner, m_runtimeDb);
}

WorkerService::~WorkerService()
{
    Stop();
}

bool WorkerService::Start()
{
    std::lock_guard<bthread::Mutex> lifecycleLock(m_lifecycleMutex);
    if (m_sweepStarted) {
        return true;
    }
    m_projection->Start();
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
    m_projection->Stop();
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

bool WorkerService::IsProjectionAvailable() const
{
    return m_runtimeDb.IsAvailable();
}

bool WorkerService::IsProjectionConverged() const
{
    return WaitProjection(std::chrono::milliseconds::zero());
}

bool WorkerService::WaitProjection(std::chrono::milliseconds timeout) const
{
    return m_projection->Wait(timeout);
}

void WorkerService::NotifySessionRemoved(const WorkerSession& session) const
{
    if (m_options.sessionRemovedCallback) {
        try {
            m_options.sessionRemovedCallback(session);
        } catch (const std::exception& error) {
            ERRLOG("Worker 会话移除通知异常：%s", error.what());
        } catch (...) {
            ERRLOG("Worker 会话移除通知发生未知异常");
        }
    }
}

void* WorkerService::ExpiryRoutine(void* argument)
{
    auto* service = static_cast<WorkerService*>(argument);
    while (service->m_running.load(std::memory_order_acquire)) {
        try {
            service->ExpireSessions();
        } catch (const std::exception& error) {
            ERRLOG("Worker 过期扫描异常：%s", error.what());
        } catch (...) {
            ERRLOG("Worker 过期扫描发生未知异常");
        }
        std::unique_lock<bthread::Mutex> waitLock(service->m_waitMutex);
        if (!service->m_running.load(std::memory_order_acquire)) {
            break;
        }
        service->m_waitCondition.wait_for(
            waitLock, static_cast<int64_t>(service->m_options.expirySweepInterval.count()) * 1000
        );
    }
    return nullptr;
}

WorkerRegisterResult WorkerService::RegisterWorker(
    const std::string& endpoint, const std::string& instanceId, std::uint32_t capacity
)
{
    auto change = CommitRegistration(endpoint, instanceId, capacity);
    PublishRegistration(change);
    return change.result;
}

WorkerRegistrationChange WorkerService::CommitRegistration(
    const std::string& endpoint, const std::string& instanceId, std::uint32_t capacity
)
{
    std::lock_guard<bthread::Mutex> lock(m_owner->mutex);
    return m_owner->directory.RegisterWorker(endpoint, instanceId, capacity, m_options.clockNow());
}

void WorkerService::PublishRegistration(const WorkerRegistrationChange& change)
{
    if (change.directoryChanged) {
        m_projection->Changed();
    }
    if (change.result.replacedSession) {
        NotifySessionRemoved(*change.result.replacedSession);
    }
}

WorkerPluginReportResult WorkerService::ApplyReleaseReport(const WorkerPluginReport& report)
{
    WorkerPluginReportResult result;
    {
        std::lock_guard<bthread::Mutex> lock(m_owner->mutex);
        result = m_owner->directory.ApplyReleaseReport(report, m_options.clockNow());
    }
    if (result.accepted) {
        m_projection->Changed();
    }
    return result;
}

ReserveResult WorkerService::ReserveWorker(
    const PluginSelection& selection, std::size_t inputBytes, std::size_t maxResultBytes
)
{
    std::lock_guard<bthread::Mutex> lock(m_owner->mutex);
    auto result = m_owner->directory.ReserveWorker(selection, inputBytes, maxResultBytes, m_options.clockNow());
    if (const auto* failure = std::get_if<ReserveFailure>(&result)) {
        return *failure;
    }
    return WorkerReservation(m_owner, std::get<WorkerLease>(std::move(result)));
}

WorkerAdmission WorkerService::CheckAdmission(
    const PluginSelection& selection, std::size_t inputBytes, std::size_t maxResultBytes
) const
{
    std::lock_guard<bthread::Mutex> lock(m_owner->mutex);
    return m_owner->directory.CheckAdmission(selection, inputBytes, maxResultBytes, m_options.clockNow());
}

std::optional<std::string> WorkerService::ResolveDataProducer(
    const std::string& nodeInstanceId, const std::string& producerInstanceId
) const
{
    std::lock_guard<bthread::Mutex> lock(m_owner->mutex);
    return m_owner->directory.ResolveDataProducer(nodeInstanceId, producerInstanceId, m_options.clockNow());
}

std::vector<PluginDescriptor> WorkerService::ListPluginDescriptors() const
{
    std::lock_guard<bthread::Mutex> lock(m_owner->mutex);
    return m_owner->directory.ListPluginDescriptors(m_options.clockNow());
}

std::vector<PluginDescriptor> WorkerService::ListPublicPluginDescriptors() const
{
    std::lock_guard<bthread::Mutex> lock(m_owner->mutex);
    return m_owner->directory.ListPublicPluginDescriptors(m_options.clockNow());
}

bool WorkerService::InvalidateSession(const WorkerDispatchTarget& target)
{
    std::optional<WorkerSession> removed;
    {
        std::lock_guard<bthread::Mutex> lock(m_owner->mutex);
        removed = m_owner->directory.InvalidateSession(target);
    }
    if (removed) {
        m_projection->Changed();
        NotifySessionRemoved(*removed);
    }
    return removed.has_value();
}

std::size_t WorkerService::ExpireSessions()
{
    std::vector<WorkerSession> removed;
    {
        std::lock_guard<bthread::Mutex> lock(m_owner->mutex);
        removed = m_owner->directory.ExpireSessions(m_options.clockNow());
    }
    if (!removed.empty()) {
        m_projection->Changed();
    }
    for (const auto& session : removed) {
        NotifySessionRemoved(session);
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

bool WorkerService::IsCurrent(const WorkerSession& session) const
{
    std::lock_guard<bthread::Mutex> lock(m_owner->mutex);
    return m_owner->directory.IsCurrent(session, m_options.clockNow());
}

}  // namespace dcp
