#include "Plugin.h"

#include <stdexcept>
#include <utility>

#include "contracts/PluginContract.h"

namespace dcp::plugin {
PluginPublication::PluginPublication(PluginContract contract, std::string displayName, PluginPublishedLimits limits)
    : m_contract(std::move(contract))
    , m_displayName(std::move(displayName))
    , m_limits(limits)
{
    if (const auto error = m_contract.Validate()) {
        throw std::invalid_argument(*error);
    }
    if (const auto error = m_limits.Validate()) {
        throw std::invalid_argument(*error);
    }
    if (m_displayName.size() > kMaxPluginDisplayNameBytes) {
        throw std::invalid_argument("插件展示名称超过字节上限");
    }
}
const PluginContract& PluginPublication::Contract() const noexcept
{
    return m_contract;
}
const PluginPublishedLimits& PluginPublication::PublishedLimits() const noexcept
{
    return m_limits;
}
std::string_view PluginPublication::DisplayName() const noexcept
{
    return m_displayName;
}
bool Plugin::InitializeResources(const PluginExecutionConfig&, std::string& error)
{
    error.clear();
    return true;
}
bool Plugin::DrainResourcesUntil(std::chrono::steady_clock::time_point)
{
    return true;
}
}  // namespace dcp::plugin
