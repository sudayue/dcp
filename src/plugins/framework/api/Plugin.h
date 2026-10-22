#ifndef DCP_PLUGINS_FRAMEWORK_API_PLUGIN_H
#define DCP_PLUGINS_FRAMEWORK_API_PLUGIN_H

#include <chrono>
#include <string>
#include <string_view>

#include "PluginExecutionConfig.h"
#include "PluginExecutionContext.h"
#include "PluginExecutionRequest.h"

namespace dcp::plugin {
using ExecutionRequest = PluginExecutionRequest;
/** @brief 一代插件实体，集中拥有发布属性、业务实现及作者资源。
 * 派生类构造只建立安全属性；后台资源由 InitializeResources 创建，失败也须允许按期限排空。
 * 运行机制与本实体共享生命周期，业务返回、完成通知和资源排空分别确认。
 */
class Plugin
{
public:
    virtual ~Plugin() = default;
    /** @brief 执行已授权操作；上下文及请求只借用到返回，子调用等待由宿主管理。 */
    virtual ExecutorOutcome Execute(const ExecutionRequest& request, const PluginExecutionContext& context) = 0;
    Plugin(const Plugin&) = delete;
    Plugin& operator=(const Plugin&) = delete;
    Plugin(Plugin&&) = delete;
    Plugin& operator=(Plugin&&) = delete;

    const PluginContract& Contract() const noexcept;
    const PluginPublishedLimits& PublishedLimits() const noexcept;
    std::string_view DisplayName() const noexcept;
    /** @brief 按冻结配置初始化本对象资源；失败填写 error，部分资源仍归本对象排空。 */
    virtual bool InitializeResources(const PluginExecutionConfig& configuration, std::string& error);
    /** @brief 在宿主首次停止期限内排空作者资源；false 保留整代，后续调用不延长期限。 */
    virtual bool DrainResourcesUntil(std::chrono::steady_clock::time_point deadline);
    /** @brief 核对完整发布接口及有效配置；供宿主资源初始化和独立 Runtime 接纳边界复用。 */
    std::optional<std::string> ValidateConfiguration(const PluginExecutionConfig& configuration) const;
    /** @brief 从不可变发布属性与有效配置生成登记投影；不反向提供执行配置。 */
    PluginAdvertisement Advertise(const PluginExecutionConfig& configuration) const;

protected:
    Plugin(PluginContract contract, std::string displayName, PluginPublishedLimits limits);

private:
    const PluginContract m_contract;
    const std::string m_displayName;
    const PluginPublishedLimits m_limits;
};
}  // namespace dcp::plugin
#endif
