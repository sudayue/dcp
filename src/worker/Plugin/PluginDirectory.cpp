#include "PluginDirectory.h"

#include <mutex>
#include <utility>

#include "Log/Log.h"

namespace dcp {
PluginDirectory::PluginDirectory(PluginDirectoryOptions options)
    : m_options(std::move(options)), m_catalog(PluginCatalogOptions{m_options.heartbeatTimeout})
{
    if (!m_options.clockNow) {
        m_options.clockNow = [] { return std::chrono::steady_clock::now(); };
    }
}

worker::TimePoint PluginDirectory::Now() const
{
    return m_options.clockNow();
}

std::string PluginDirectory::BuildRouteKey(const worker::PluginInfo& identity)
{
    return PluginCatalog::BuildRouteKey(identity);
}

RegisterResult PluginDirectory::ReplaceVerified(const worker::RegisterPluginCommand& command)
{
    RegisterResult result;
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        result = m_catalog.ReplaceVerified(command, Now());
    }
    if (result.IsChanged()) {
        INFOLOG("Plugin 实例已注册: route_key=%s instance_id=%s endpoint=%s",
                BuildRouteKey(result.instance.identity).c_str(), result.instance.instanceId.c_str(),
                result.instance.rpcEndpoint.c_str());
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

std::optional<worker::PluginRemoved> PluginDirectory::Remove(const worker::RuntimeToken& expected,
                                                             worker::PluginRemovalReason reason)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_catalog.Remove(expected, reason);
}

std::optional<worker::PluginTarget> PluginDirectory::Select(const execution_contract::RouteKey& routeKey)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_catalog.Select(routeKey, Now());
}

std::optional<worker::PluginInstance> PluginDirectory::SelectInstance(const execution_contract::RouteKey& routeKey)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_catalog.SelectInstance(routeKey, Now());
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
