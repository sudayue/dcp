
#include "PluginDirectory.h"

#include <algorithm>
#include <chrono>
#include <mutex>
#include <stdexcept>
#include <utility>

#include "infra/identity/Uuid.h"
#include "infra/log/Log.h"

namespace dcp {
PluginReservation::PluginReservation(PluginDirectory& directory, node_execution::PluginTarget target) noexcept
    : m_directory(&directory)
    , m_target(std::move(target))
{
}
PluginReservation::PluginReservation(PluginReservation&& other) noexcept
    : m_directory(std::exchange(other.m_directory, nullptr))
    , m_target(std::move(other.m_target))
{
}
PluginReservation& PluginReservation::operator=(PluginReservation&& other) noexcept
{
    if (this != &other) {
        Release();
        m_directory = std::exchange(other.m_directory, nullptr);
        m_target = std::move(other.m_target);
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
    return m_catalog.BeginRegistration(std::move(attempt), std::move(sessionId), now);
}

RegisterResult PluginDirectory::RegisterPlugin(std::string_view sessionId, PluginInstanceAdvertisement command)
{
    const auto release = command.advertisement.contract.release;
    RegisterResult result;
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        result = m_catalog.RegisterPlugin(sessionId, std::move(command), Now());
        if (result.IsChanged()) {
            m_advertisements.reset();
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
        m_advertisements.reset();
    }
    return removed;
}

bool PluginDirectory::CancelRegistration(const node_execution::PluginRegistrationToken& expected)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto cancelled = m_catalog.CancelRegistration(expected);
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
        m_advertisements.reset();
        return {true, std::move(removed)};
    }
    const bool cancelled = m_catalog.CancelRegistration(expected);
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
    return PluginReservation(*this, std::move(*target));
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
    if (!removed.empty()) {
        m_advertisements.reset();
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
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto now = Now();
    if (m_advertisements && now >= m_advertisementSampledAt && now < m_advertisementValidUntil) {
        return m_advertisements;
    }
    auto snapshot = m_catalog.CaptureAdvertisements(now);
    auto advertisements =
        std::make_shared<const std::vector<PluginInstanceAdvertisement>>(std::move(snapshot.instances));
    m_advertisements = std::move(advertisements);
    m_advertisementSampledAt = now;
    m_advertisementValidUntil = snapshot.validUntil;
    return m_advertisements;
}

std::vector<node_execution::PluginRemoved> PluginDirectory::Clear(node_execution::PluginRemovalReason reason)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    auto removed = m_catalog.Clear(reason);
    if (!removed.empty()) {
        m_advertisements.reset();
    }
    return removed;
}

std::size_t PluginDirectory::Count() const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_catalog.Count(Now());
}
}  // namespace dcp
