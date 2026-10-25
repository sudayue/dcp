
#include "PluginDirectory.h"

#include <algorithm>
#include <chrono>
#include <mutex>
#include <stdexcept>
#include <utility>

#include "contracts/PluginMemory.h"
#include "infra/identity/Uuid.h"
#include "infra/log/Log.h"

namespace dcp {
PluginReservation::PluginReservation(
    PluginDirectory& directory, node_execution::PluginTarget target, std::shared_ptr<memory::MemoryLease> memory
) noexcept
    : m_directory(&directory)
    , m_memory(std::move(memory))
    , m_target(std::move(target))
{
}
PluginReservation::PluginReservation(PluginReservation&& other) noexcept
    : m_directory(std::exchange(other.m_directory, nullptr))
    , m_memory(std::move(other.m_memory))
    , m_target(std::move(other.m_target))
{
}
PluginReservation& PluginReservation::operator=(PluginReservation&& other) noexcept
{
    if (this != &other) {
        Release();
        m_directory = std::exchange(other.m_directory, nullptr);
        m_target = std::move(other.m_target);
        m_memory = std::move(other.m_memory);
    }
    return *this;
}
PluginReservation::~PluginReservation() noexcept
{
    Release();
}
void PluginReservation::Release() noexcept
{
    if (auto* directory = std::exchange(m_directory, nullptr)) {
        directory->Release(m_target);
    }
}
const node_execution::PluginTarget& PluginReservation::Target() const noexcept
{
    return m_target;
}

PluginDirectory::PluginDirectory(PluginDirectoryOptions options)
    : m_options(std::move(options))
    , m_catalog(PluginCatalogOptions{m_options.heartbeatTimeout, m_options.maxInputSize})
{
    if (!m_options.clockNow) {
        m_options.clockNow = [] { return std::chrono::steady_clock::now(); };
    }
}

node_execution::TimePoint PluginDirectory::Now() const
{
    return m_options.clockNow();
}

node_execution::BeginRegistrationResult PluginDirectory::BeginRegistration(
    node_execution::PluginRegistrationAttempt attempt
)
{
    auto sessionId = GenerateUuidV4();
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto now = Now();
    m_catalog.ExpirePending(now);
    ReleasePendingMemory();
    if (!m_catalog.PendingSession(attempt, now).empty()) {
        return m_catalog.BeginRegistration(std::move(attempt), std::move(sessionId), now);
    }
    decltype(m_pendingRegistrationMemory) prepared;
    if (m_options.memoryBudget) {
        // 覆盖两份握手身份、会话字符串和两张有界容器的节点；不依赖完整广告大小。
        const auto bytes = 2 * (attempt.instanceId.size() + attempt.rpcEndpoint.size() + attempt.attemptId.size() +
                                sessionId.size() + sizeof(node_execution::PluginRegistrationAttempt) + 1024);
        auto acquired = m_options.memoryBudget->TryAcquire(bytes);
        if (!acquired) {
            return {false, "插件登记握手的进程内存预算不足", {}};
        }
        prepared.emplace(sessionId, std::move(*acquired));
    }
    auto result = m_catalog.BeginRegistration(std::move(attempt), std::move(sessionId), now);
    ReleasePendingMemory();
    if (result.success && !prepared.empty()) {
        m_pendingRegistrationMemory.insert(prepared.extract(prepared.begin()));
    }
    return result;
}

RegisterResult PluginDirectory::RegisterPlugin(std::string_view sessionId, PluginInstanceAdvertisement command)
{
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        const auto now = Now();
        if (m_catalog.ContainsRegistration({command.rpcEndpoint, command.instanceId, std::string(sessionId)}, now)) {
            // 响应丢失后的精确提交重试复用当前登记预算，不要求第二份完整广告的预算。
            return m_catalog.RegisterPlugin(sessionId, std::move(command), now);
        }
    }
    const auto release = command.advertisement.contract.release;
    std::shared_ptr<memory::MemoryLease> held;
    std::size_t residentBytes = 0;
    if (m_options.memoryBudget) {
        residentBytes = PluginInstanceMemoryBytes(command);
        if (residentBytes > std::numeric_limits<std::size_t>::max() / 3 - 1024) {
            return {RegisterStatus::kInvalid, "插件登记内存包络溢出", {}};
        }
        residentBytes += 1024;
        // 覆盖输入广告、准备中的冻结记录及容器临时空间；返回值和移除通知仅携带准确身份。
        auto acquired = m_options.memoryBudget->TryAcquire(residentBytes * 3);
        if (!acquired) {
            return {RegisterStatus::kConflict, "插件登记的进程内存预算不足", {}};
        }
        held = std::make_shared<memory::MemoryLease>(std::move(*acquired));
    }
    decltype(m_registrationMemory) preparedMemory;
    if (held) {
        preparedMemory.emplace(command.rpcEndpoint, held);
    }
    RegisterResult result;
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        result = m_catalog.RegisterPlugin(sessionId, std::move(command), Now());
        ReleasePendingMemory();
        if (result.IsChanged() && held) {
            const auto old = m_registrationMemory.find(result.instance.rpcEndpoint);
            if (old != m_registrationMemory.end()) {
                m_registrationMemory.erase(old);
            }
            held->Resize(residentBytes);
            m_registrationMemory.insert(preparedMemory.extract(preparedMemory.begin()));
        }
    }
    if (result.IsChanged()) {
        INFOLOG(
            "插件实例已注册：plugin_id=%s version=%s instance_id=%s endpoint=%s", release.pluginId.c_str(),
            release.version.c_str(), result.instance.instanceId.c_str(), result.instance.rpcEndpoint.c_str()
        );
    }
    return result;
}

std::vector<node_execution::PluginRemoved> PluginDirectory::Expire()
{
    return Expire(Now());
}

bool PluginDirectory::Touch(const node_execution::PluginRegistrationToken& expected)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_catalog.Touch(expected, Now());
}

std::optional<node_execution::PluginRemoved> PluginDirectory::Remove(
    const node_execution::PluginRegistrationToken& expected, node_execution::PluginRemovalReason reason
)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    auto removed = m_catalog.Remove(expected, reason);
    if (removed) {
        m_registrationMemory.erase(expected.rpcEndpoint);
    }
    return removed;
}

bool PluginDirectory::CancelRegistration(const node_execution::PluginRegistrationToken& expected)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto cancelled = m_catalog.CancelRegistration(expected);
    ReleasePendingMemory();
    return cancelled;
}

node_execution::RegistrationCloseResult PluginDirectory::CloseRegistration(
    const node_execution::PluginRegistrationToken& expected
)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    // 活动登记和待提交握手共用一次同步边界，不能在两次查找之间让 Commit 穿过注销。
    auto removed = m_catalog.Remove(expected, node_execution::PluginRemovalReason::kUnregistered);
    if (removed) {
        m_registrationMemory.erase(expected.rpcEndpoint);
        return {true, std::move(removed)};
    }
    const bool cancelled = m_catalog.CancelRegistration(expected);
    ReleasePendingMemory();
    return {cancelled, std::nullopt};
}

std::optional<PluginReservation> PluginDirectory::Reserve(
    const PluginSelection& selection, std::size_t inputSize, std::string_view expectedInstanceId
)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    auto target = m_catalog.Reserve(selection, inputSize, Now(), expectedInstanceId);
    if (!target) {
        return std::nullopt;
    }
    const auto held = m_registrationMemory.find(target->rpcEndpoint);
    return PluginReservation(*this, std::move(*target), held == m_registrationMemory.end() ? nullptr : held->second);
}
void PluginDirectory::Release(const node_execution::PluginTarget& target) noexcept
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    m_catalog.Release(target);
}

bool PluginDirectory::Contains(const node_execution::RuntimeToken& token) const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_catalog.Contains(token, Now());
}

std::optional<node_execution::PluginInstance> PluginDirectory::Find(std::string_view instanceId) const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_catalog.Find(instanceId, Now());
}

std::vector<node_execution::PluginRemoved> PluginDirectory::Expire(node_execution::TimePoint now)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    auto removed = m_catalog.Expire(now);
    ReleasePendingMemory();
    for (const auto& entry : removed) {
        m_registrationMemory.erase(entry.instance.rpcEndpoint);
    }
    return removed;
}

node_execution::PluginProjection PluginDirectory::Capture() const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_catalog.Capture(Now());
}

std::shared_ptr<const std::vector<PluginInstanceAdvertisement>> PluginDirectory::CaptureAdvertisements() const
{
    struct OwnedAdvertisements
    {
        memory::MemoryLease memory;
        std::vector<PluginInstanceAdvertisement> instances;
    };
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto now = Now();
    memory::MemoryLease held;
    if (m_options.memoryBudget) {
        const auto snapshotBytes = m_catalog.AdvertisementSnapshotBytes(now);
        if (snapshotBytes > (std::numeric_limits<std::size_t>::max() - sizeof(OwnedAdvertisements)) / 2) {
            throw std::runtime_error("插件目录快照内存包络溢出");
        }
        auto acquired = m_options.memoryBudget->TryAcquire(snapshotBytes * 2 + sizeof(OwnedAdvertisements));
        if (!acquired) {
            throw std::runtime_error("插件目录快照的进程内存预算不足");
        }
        held = std::move(*acquired);
    }
    auto owned =
        std::make_shared<OwnedAdvertisements>(OwnedAdvertisements{std::move(held), m_catalog.CaptureAdvertisements(now)}
        );
    return std::shared_ptr<const std::vector<PluginInstanceAdvertisement>>(owned, &owned->instances);
}

std::vector<node_execution::PluginRemoved> PluginDirectory::Clear(node_execution::PluginRemovalReason reason)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    auto removed = m_catalog.Clear(reason);
    m_registrationMemory.clear();
    m_pendingRegistrationMemory.clear();
    return removed;
}

void PluginDirectory::ReleasePendingMemory()
{
    for (auto iterator = m_pendingRegistrationMemory.begin(); iterator != m_pendingRegistrationMemory.end();) {
        if (!m_catalog.HasPendingRegistration(iterator->first)) {
            iterator = m_pendingRegistrationMemory.erase(iterator);
        } else {
            ++iterator;
        }
    }
}

std::size_t PluginDirectory::Count() const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_catalog.Count(Now());
}
}  // namespace dcp
