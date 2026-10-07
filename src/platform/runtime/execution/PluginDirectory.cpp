#include "PluginDirectory.h"

#include <algorithm>
#include <mutex>
#include <utility>

#include "Log/Log.h"

namespace dcp {
PluginReservation::PluginReservation(PluginDirectory& directory, worker::PluginTarget target) noexcept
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
const worker::PluginTarget& PluginReservation::Target() const noexcept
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

worker::TimePoint PluginDirectory::Now() const
{
    return m_options.clockNow();
}

RegisterResult PluginDirectory::ReplaceVerified(const worker::RegisterPluginCommand& command)
{
    auto effective = command;
    const auto advertisement = MakePluginAdvertisement(command.descriptor, command.policy);
    effective.policy = PluginInstancePolicy{advertisement.enabledOperations, advertisement.maxLiveSessions};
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
            result.instance.descriptor.pluginId.c_str(), result.instance.descriptor.version.c_str(),
            result.instance.instanceId.c_str(), result.instance.rpcEndpoint.c_str()
        );
    }
    return result;
}

std::vector<worker::PluginRemoved> PluginDirectory::Expire()
{
    return Expire(Now());
}

bool PluginDirectory::Touch(const worker::RuntimeToken& expected)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_catalog.Touch(expected, Now());
}

std::optional<worker::PluginRemoved> PluginDirectory::Remove(
    const worker::RuntimeToken& expected, worker::PluginRemovalReason reason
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
void PluginDirectory::Release(const worker::PluginTarget& target) noexcept
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    m_catalog.Release(target);
}

bool PluginDirectory::Contains(const worker::RuntimeToken& token) const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_catalog.Contains(token, Now());
}

std::optional<worker::PluginInstance> PluginDirectory::Find(std::string_view instanceId) const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_catalog.Find(instanceId, Now());
}

std::vector<worker::PluginRemoved> PluginDirectory::Expire(worker::TimePoint now)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_catalog.Expire(now);
}

worker::PluginProjection PluginDirectory::Capture() const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_catalog.Capture(Now());
}

std::vector<worker::PluginRemoved> PluginDirectory::Clear(worker::PluginRemovalReason reason)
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
