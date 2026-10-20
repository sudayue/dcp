#include "Plugin.h"

#include <limits>
#include <stdexcept>
#include <utility>

#include "PluginExecutor.h"
#include "WorkflowContext.h"

namespace dcp::plugin {
Plugin::Plugin(PluginContract contract, std::string displayName, PluginPublishedLimits limits)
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
const PluginContract& Plugin::Contract() const noexcept
{
    return m_contract;
}
const PluginPublishedLimits& Plugin::PublishedLimits() const noexcept
{
    return m_limits;
}
std::string_view Plugin::DisplayName() const noexcept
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
std::optional<std::string> Plugin::ValidateConfiguration(const PluginExecutionConfig& configuration) const
{
    for (const auto& operation : m_contract.operations) {
        if ((operation.kind == PluginOperationKind::kCompute && !dynamic_cast<const PluginExecutor*>(this)) ||
            (operation.kind == PluginOperationKind::kWorkflow && !dynamic_cast<const PluginWorkflowExecutor*>(this))) {
            return "完整发布合同缺少对应业务接口";
        }
    }
    if (const auto error = Advertise(configuration).Validate()) {
        return error;
    }
    if (configuration.maxQueuedTasks > m_limits.maxQueuedTasks ||
        configuration.maxQueuedInputBytes > m_limits.maxQueuedInputBytes ||
        (configuration.maxQueuedTasks != 0 && configuration.maxQueuedInputBytes == 0) ||
        configuration.maxActiveExecutions > std::numeric_limits<std::size_t>::max() - configuration.maxQueuedTasks) {
        return "实际排队预算无效或超过发布上限";
    }
    if (configuration.maxLiveSessions > 65536 || configuration.maxRetainedInputBytes == 0 ||
        configuration.allowedThreads == 0) {
        return "实际会话、输入总额或线程预算无效";
    }
    if (configuration.Enables(PluginOperationKind::kWorkflow) &&
        (configuration.maxCallInputBytes == 0 ||
         configuration.maxCallInputBytes > configuration.maxRetainedInputBytes || configuration.maxCallWindow == 0 ||
         configuration.maxCallWindow > 1024)) {
        return "Workflow 子调用输入或窗口预算无效";
    }
    if (configuration.executionTimeout.count() < 0 || configuration.shutdownTimeout.count() <= 0) {
        return "执行或停止期限无效";
    }
    return std::nullopt;
}
PluginAdvertisement Plugin::Advertise(const PluginExecutionConfig& configuration) const
{
    return {
        m_contract,
        m_displayName,
        m_limits,
        configuration.operations,
        configuration.maxLiveSessions,
        configuration.maxActiveExecutions
    };
}
}  // namespace dcp::plugin
