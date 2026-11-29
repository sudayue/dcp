#ifndef DCP_TEST_PLUGINS_FRAMEWORK_PLUGIN_TEST_FIXTURE_H
#define DCP_TEST_PLUGINS_FRAMEWORK_PLUGIN_TEST_FIXTURE_H

#include <functional>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <utility>

#include "plugins/framework/api/Plugin.h"
#include "plugins/framework/execution/PluginInstanceConfiguration.h"
#include "plugins/framework/execution/PluginRuntime.h"
#include "support/ExecutionFixture.h"
#include "support/PluginRegistrationTestSupport.h"

namespace dcp::plugin::test_fixture {
/** @brief 测试按值调整后冻结新配置，不改变已启动运行时持有的来源。 */
template <typename TConfigure>
void ConfigureExecution(ExecutionRuntimeOptions& options, TConfigure configure)
{
    auto configuration = *options.configuration;
    configure(configuration);
    options.configuration = std::make_shared<const PluginInstanceConfiguration>(std::move(configuration));
}

/** @brief 显式拥有测试业务实现的单一插件实体；用于真实 Runtime/Host 消费接口。 */
class TestPlugin : public Plugin
{
public:
    TestPlugin()
        : TestPlugin(dcp::test::TestDescriptor())
    {
    }
    explicit TestPlugin(PluginAdvertisement publication)
        : Plugin(std::move(publication.contract), std::move(publication.displayName), publication.publishedLimits)
    {
    }
};

class PluginEntity final : public Plugin
{
public:
    PluginEntity(
        PluginAdvertisement publication, std::shared_ptr<Plugin> compute = {}, std::shared_ptr<Plugin> workflow = {}
    )
        : Plugin(std::move(publication.contract), std::move(publication.displayName), publication.publishedLimits)
        , m_compute(std::move(compute))
        , m_workflow(std::move(workflow))
    {
    }
    ExecutorOutcome Execute(const ExecutionRequest& request, const PluginExecutionContext& context) override
    {
        if (m_workflow && (!m_compute || request.operation != Contract().operations.front().name)) {
            return m_workflow->Execute(request, context);
        }
        if (m_compute) {
            return m_compute->Execute(request, context);
        }
        return ExecutorOutcome::Rejected(execution_contract::ExecutionCode::kUnavailable, "测试未装配业务处理");
    }
    bool InitializeResources(const PluginExecutionConfig& configuration, std::string& error) override
    {
        return initialize ? initialize(configuration, error) : Plugin::InitializeResources(configuration, error);
    }
    bool DrainResourcesUntil(std::chrono::steady_clock::time_point deadline) override
    {
        return drain ? drain(deadline) : true;
    }
    std::function<bool(const PluginExecutionConfig&, std::string&)> initialize;
    std::function<bool(std::chrono::steady_clock::time_point)> drain;

private:
    std::shared_ptr<Plugin> m_compute;
    std::shared_ptr<Plugin> m_workflow;
};
inline PluginRuntimeConfiguration Configuration(const PluginAdvertisement& publication)
{
    const auto advertisement = dcp::test::EnableAllOperations(publication);
    PluginRuntimeConfiguration result;
    result.author.operations = advertisement.enabledOperations;
    result.author.maxActiveExecutions = advertisement.maxActiveExecutions;
    result.maxLiveSessions = advertisement.maxLiveSessions;
    result.maxQueuedTasks = advertisement.publishedLimits.maxQueuedTasks;
    result.maxQueuedInputBytes = advertisement.publishedLimits.maxQueuedInputBytes;
    return result;
}
}  // namespace dcp::plugin::test_fixture
#endif
