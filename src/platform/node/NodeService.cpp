
#include "NodeService.h"

#include <chrono>
#include <condition_variable>
#include <exception>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>

#include "NodeDirectoryOwner.h"
#include "contracts/PluginContract.h"
#include "infra/log/Log.h"

namespace dcp {
NodeService::NodeService(NodeServiceOptions options)
    : m_options(std::move(options))
    , m_owner(std::make_shared<NodeDirectoryOwner>(m_options.heartbeatTimeout))
{
    if (m_options.expirySweepInterval.count() <= 0 ||
        m_options.expirySweepInterval.count() > std::numeric_limits<int>::max()) {
        throw std::invalid_argument("节点扫描间隔必须为有效的正 int 毫秒数");
    }
    if (!m_options.clockNow) {
        m_options.clockNow = []() { return std::chrono::steady_clock::now(); };
    }
}

NodeService::~NodeService()
{
    Stop();
}

void NodeDirectoryOwner::NotifyCapacityChanged() noexcept
{
    std::lock_guard<bthread::Mutex> lock(notificationMutex);
    if (capacityChanged) {
        try {
            capacityChanged();
        } catch (...) {
            ERRLOG("容量变化通知异常，保留目录状态");
        }
    }
}
void NodeService::SetCapacityChanged(std::function<void()> notify)
{
    std::lock_guard<bthread::Mutex> lock(m_owner->notificationMutex);
    m_owner->capacityChanged = std::move(notify);
}

bool NodeService::Start()
{
    std::lock_guard<bthread::Mutex> lifecycleLock(m_lifecycleMutex);
    if (m_sweepStarted) {
        return true;
    }
    m_running.store(true, std::memory_order_release);
    if (bthread_start_background(&m_sweepBthread, nullptr, &NodeService::ExpiryRoutine, this) != 0) {
        m_running.store(false, std::memory_order_release);
        return false;
    }
    m_sweepStarted = true;
    return true;
}

void NodeService::Stop()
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

std::vector<NodeSnapshot> NodeService::CaptureSnapshot() const
{
    std::lock_guard<bthread::Mutex> lock(m_owner->mutex);
    return m_owner->directory.CaptureSnapshot();
}
void NodeService::NotifyDirectoryChanged() const
{
    m_owner->NotifyCapacityChanged();
    if (m_options.directoryChangedCallback) {
        try {
            m_options.directoryChangedCallback();
        } catch (...) {
            ERRLOG("节点变化通知异常，保留业务状态");
        }
    }
}

void NodeService::NotifySessionRemoved(const NodeSessionIdentity& session) const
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

void* NodeService::ExpiryRoutine(void* argument)
{
    auto* service = static_cast<NodeService*>(argument);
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

NodeRegisterResult NodeService::RegisterNode(
    const std::string& endpoint, const std::string& instanceId, std::uint32_t capacity, std::uint32_t computeCapacity
)
{
    auto change = CommitRegistration(endpoint, instanceId, capacity, computeCapacity);
    PublishRegistration(change);
    return change.result;
}

NodeRegistrationChange NodeService::CommitRegistration(
    const std::string& endpoint, const std::string& instanceId, std::uint32_t capacity, std::uint32_t computeCapacity
)
{
    std::lock_guard<bthread::Mutex> lock(m_owner->mutex);
    return m_owner->directory.RegisterNode(endpoint, instanceId, capacity, m_options.clockNow(), computeCapacity);
}

void NodeService::PublishRegistration(const NodeRegistrationChange& change)
{
    if (change.directoryChanged) {
        NotifyDirectoryChanged();
    }
    if (change.result.replacedSession) {
        NotifySessionRemoved(*change.result.replacedSession);
    }
}

NodePluginReportResult NodeService::ApplyReleaseReport(const NodePluginReport& report)
{
    NodePluginReportResult result;
    {
        std::lock_guard<bthread::Mutex> lock(m_owner->mutex);
        result = m_owner->directory.ApplyReleaseReport(report, m_options.clockNow());
    }
    if (result.accepted) {
        NotifyDirectoryChanged();
    }
    return result;
}

ReserveResult NodeService::ReserveNode(
    const PluginSelection& selection, std::size_t inputSize, std::size_t maxResultSize
)
{
    std::lock_guard<bthread::Mutex> lock(m_owner->mutex);
    auto result = m_owner->directory.ReserveNode(selection, inputSize, maxResultSize, m_options.clockNow());
    if (const auto* failure = std::get_if<ReserveFailure>(&result)) {
        return *failure;
    }
    return NodeReservation(m_owner, std::get<NodeLease>(std::move(result)));
}

ReserveResult NodeService::ReserveChildNode(
    const PluginSelection& selection, std::size_t inputSize, std::size_t maxResultSize
)
{
    std::lock_guard<bthread::Mutex> lock(m_owner->mutex);
    auto result = m_owner->directory.ReserveChildNode(selection, inputSize, maxResultSize, m_options.clockNow());
    if (const auto* failure = std::get_if<ReserveFailure>(&result)) {
        return *failure;
    }
    return NodeReservation(m_owner, std::get<NodeLease>(std::move(result)));
}

NodeAdmission NodeService::CheckAdmission(
    const PluginSelection& selection, std::size_t inputSize, std::size_t maxResultSize
) const
{
    std::lock_guard<bthread::Mutex> lock(m_owner->mutex);
    return m_owner->directory.CheckAdmission(selection, inputSize, maxResultSize, m_options.clockNow());
}

std::vector<PluginDefinition> NodeService::ListPluginPublications() const
{
    std::lock_guard<bthread::Mutex> lock(m_owner->mutex);
    return m_owner->directory.ListPluginPublications(m_options.clockNow());
}

std::vector<PluginDefinition> NodeService::ListPublicPluginPublications() const
{
    std::lock_guard<bthread::Mutex> lock(m_owner->mutex);
    return m_owner->directory.ListPublicPluginPublications(m_options.clockNow());
}

std::shared_ptr<const PluginReleaseSnapshot> NodeService::FreezeReleases() const
{
    std::lock_guard<bthread::Mutex> lock(m_owner->mutex);
    return m_owner->directory.FreezeReleases(m_options.clockNow());
}

std::variant<RootSelection, RootSelectionFailure> NodeService::PreparePublicRoot(
    const std::string& pluginId, PayloadEncoding inputEncoding, std::size_t inputSize, std::size_t maxResultSize
) const
{
    std::lock_guard<bthread::Mutex> lock(m_owner->mutex);
    return m_owner->directory.PreparePublicRoot(
        pluginId, inputEncoding, inputSize, maxResultSize, m_options.clockNow()
    );
}

bool NodeService::InvalidateSession(const NodeDispatchTarget& target)
{
    std::optional<NodeSessionIdentity> removed;
    {
        std::lock_guard<bthread::Mutex> lock(m_owner->mutex);
        removed = m_owner->directory.InvalidateSession(target);
    }
    if (removed) {
        NotifyDirectoryChanged();
        NotifySessionRemoved(*removed);
    }
    return removed.has_value();
}

std::size_t NodeService::ExpireSessions()
{
    std::vector<NodeSessionIdentity> removed;
    {
        std::lock_guard<bthread::Mutex> lock(m_owner->mutex);
        removed = m_owner->directory.ExpireSessions(m_options.clockNow());
    }
    if (!removed.empty()) {
        NotifyDirectoryChanged();
    }
    for (const auto& session : removed) {
        NotifySessionRemoved(session);
    }
    return removed.size();
}

bool NodeService::TouchNode(const NodeSessionIdentity& session)
{
    std::lock_guard<bthread::Mutex> lock(m_owner->mutex);
    return m_owner->directory.TouchNode(session, m_options.clockNow());
}

std::size_t NodeService::NodeCount() const
{
    std::lock_guard<bthread::Mutex> lock(m_owner->mutex);
    return m_owner->directory.NodeCount();
}

bool NodeService::HasNode(const std::string& endpoint) const
{
    std::lock_guard<bthread::Mutex> lock(m_owner->mutex);
    return m_owner->directory.HasNode(endpoint);
}

bool NodeService::IsCurrent(const NodeSessionIdentity& session) const
{
    std::lock_guard<bthread::Mutex> lock(m_owner->mutex);
    return m_owner->directory.IsCurrent(session, m_options.clockNow());
}

}  // namespace dcp
