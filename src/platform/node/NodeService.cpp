
#include "NodeService.h"

#include <chrono>
#include <exception>
#include <limits>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <utility>

#include "NodeDirectoryOwner.h"
#include "NodeReportLimits.h"
#include "contracts/PluginRegistration.h"
#include "infra/log/Log.h"
#include "infra/memory/MemoryBudget.h"

namespace dcp {
namespace {
struct OwnedNodeReport
{
    memory::MemoryLease memory;
    NodePluginReport report;
};
}  // namespace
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

void NodeService::ConfigureNotifications(
    std::function<void(const NodeSessionIdentity&)> removed, std::function<void()> changed
)
{
    std::lock_guard<bthread::Mutex> lifecycleLock(m_lifecycleMutex);
    if (m_sweepStarted) {
        throw std::logic_error("节点目录运行时不能更换通知接收者");
    }
    m_options.sessionRemovedCallback = std::move(removed);
    m_options.directoryChangedCallback = std::move(changed);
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
            waitLock,
            std::chrono::duration_cast<std::chrono::microseconds>(service->m_options.expirySweepInterval).count()
        );
    }
    return nullptr;
}

NodeRegisterResult NodeService::RegisterNode(
    const std::string& endpoint, const std::string& instanceId, std::uint32_t capacity
)
{
    auto change = CommitRegistration(endpoint, instanceId, capacity);
    PublishRegistration(change);
    return change.result;
}

NodeRegistrationChange NodeService::CommitRegistration(
    const std::string& endpoint, const std::string& instanceId, std::uint32_t capacity
)
{
    std::lock_guard<bthread::Mutex> lock(m_owner->mutex);
    return m_owner->directory.RegisterNode(endpoint, instanceId, capacity, m_options.clockNow());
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
    // 一份持续目录正文加两份验证/索引准备的短时包络；先预留再复制，失败不改变权威目录。
    const auto residentBytes = NodeReportMemoryBytes(report);
    memory::MemoryLease held;
    if (m_options.memoryBudget) {
        if (residentBytes > std::numeric_limits<std::size_t>::max() / 3) {
            return {false, "插件目录内存包络溢出"};
        }
        auto acquired = m_options.memoryBudget->TryAcquire(residentBytes * 3);
        if (!acquired) {
            return {false, "插件目录提交的进程内存预算不足"};
        }
        held = std::move(*acquired);
    }
    auto owned = std::make_shared<OwnedNodeReport>(OwnedNodeReport{std::move(held), report});
    const std::shared_ptr<const NodePluginReport> published(owned, &owned->report);
    NodePluginReportResult result;
    {
        std::lock_guard<bthread::Mutex> lock(m_owner->mutex);
        result = m_owner->directory.ApplyReleaseReport(published, m_options.clockNow());
    }
    if (owned->memory) {
        owned->memory.Resize(residentBytes);
    }
    if (result.accepted) {
        NotifyDirectoryChanged();
    }
    return result;
}

ReserveResult NodeService::ReserveNode(const PluginSelection& selection, std::size_t inputSize)
{
    std::lock_guard<bthread::Mutex> lock(m_owner->mutex);
    auto result = m_owner->directory.ReserveNode(selection, inputSize, m_options.clockNow());
    if (const auto* failure = std::get_if<ReserveFailure>(&result)) {
        return *failure;
    }
    return NodeReservation(m_owner, std::get<NodeLease>(std::move(result)));
}

NodeAdmission NodeService::CheckAdmission(const PluginSelection& selection, std::size_t inputSize) const
{
    std::lock_guard<bthread::Mutex> lock(m_owner->mutex);
    return m_owner->directory.CheckAdmission(selection, inputSize, m_options.clockNow());
}

PluginDiscoveryResult NodeService::ListPluginPublications(std::size_t maxProfiles, std::string_view pluginId) const
{
    std::lock_guard<bthread::Mutex> lock(m_owner->mutex);
    return m_owner->directory.ListPluginPublications(m_options.clockNow(), maxProfiles, pluginId);
}

std::shared_ptr<const PluginReleaseSnapshot> NodeService::FreezeReleases() const
{
    std::lock_guard<bthread::Mutex> lock(m_owner->mutex);
    return m_owner->directory.FreezeReleases(m_options.clockNow());
}

std::variant<RootSelection, RootSelectionFailure> NodeService::PrepareRoot(
    const std::string& pluginId, PayloadEncoding inputEncoding, std::size_t inputSize, std::size_t maxResultSize
) const
{
    std::lock_guard<bthread::Mutex> lock(m_owner->mutex);
    return m_owner->directory.PrepareRoot(pluginId, inputEncoding, inputSize, maxResultSize, m_options.clockNow());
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
