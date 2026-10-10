
#include "PluginDirectory.h"

#include <algorithm>
#include <mutex>
#include <utility>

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
    , m_catalog(PluginCatalogOptions{m_options.heartbeatTimeout})
{
    if (!m_options.clockNow) {
        m_options.clockNow = [] { return std::chrono::steady_clock::now(); };
    }
}

node_execution::TimePoint PluginDirectory::Now() const
{
    return m_options.clockNow();
}

RegisterResult PluginDirectory::ReplaceVerified(const node_execution::RegisterPluginCommand& command)
{
    auto effective = command;
    if (!command.policy) {
        return {RegisterStatus::kInvalid, "登记必须提供明确实例能力", {}};
    }
    const PluginAdvertisement advertisement{
        command.descriptor, command.policy->enabledOperations, command.policy->maxLiveSessions
    };
    effective.policy = PluginCapabilities{advertisement.enabledOperations, advertisement.maxLiveSessions};
    for (auto& capability : effective.policy->enabledOperations) {
        capability.maxInputBytes = std::min(capability.maxInputBytes, m_options.maxInputBytes);
    }
    RegisterResult result;
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        result = m_catalog.ReplaceVerified(effective, Now());
    }
    if (result.IsChanged()) {
        INFOLOG(
            "插件实例已注册：plugin_id=%s version=%s instance_id=%s endpoint=%s",
            result.instance.descriptor.release.pluginId.c_str(), result.instance.descriptor.release.version.c_str(),
            result.instance.instanceId.c_str(), result.instance.rpcEndpoint.c_str()
        );
    }
    return result;
}

std::vector<node_execution::PluginRemoved> PluginDirectory::Expire()
{
    return Expire(Now());
}

bool PluginDirectory::Touch(const node_execution::RuntimeToken& expected)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_catalog.Touch(expected, Now());
}

std::optional<node_execution::PluginRemoved> PluginDirectory::Remove(
    const node_execution::RuntimeToken& expected, node_execution::PluginRemovalReason reason
)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_catalog.Remove(expected, reason);
}

std::optional<PluginReservation> PluginDirectory::Reserve(
    const PluginSelection& selection, std::size_t inputBytes, std::size_t maxResultBytes,
    std::string_view expectedInstanceId
)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    auto target = m_catalog.Reserve(selection, inputBytes, maxResultBytes, Now(), expectedInstanceId);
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
    return m_catalog.Expire(now);
}

node_execution::PluginProjection PluginDirectory::Capture() const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_catalog.Capture(Now());
}

std::vector<node_execution::PluginRemoved> PluginDirectory::Clear(node_execution::PluginRemovalReason reason)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_catalog.Clear(reason);
}

std::size_t PluginDirectory::Count() const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_catalog.Count(Now());
}
}  // namespace dcp
