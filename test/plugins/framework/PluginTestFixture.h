#ifndef DCP_TEST_PLUGINS_FRAMEWORK_PLUGIN_TEST_FIXTURE_H
#define DCP_TEST_PLUGINS_FRAMEWORK_PLUGIN_TEST_FIXTURE_H

#include <functional>
#include <memory>
#include <utility>

#include "plugins/framework/api/Plugin.h"
#include "plugins/framework/api/PluginExecutor.h"
#include "plugins/framework/api/WorkflowContext.h"
#include "plugins/framework/execution/PluginInstanceConfiguration.h"
#include "support/PluginRegistrationTestSupport.h"

namespace dcp::plugin::test_fixture {
/** @brief 显式拥有测试业务实现的单一插件实体；用于真实 Runtime/Host 消费接口。 */
class PluginEntity final : public Plugin, public PluginExecutor, public PluginWorkflowExecutor
{
public:
    PluginEntity(
        PluginAdvertisement publication, std::shared_ptr<PluginExecutor> compute = {},
        std::shared_ptr<PluginWorkflowExecutor> workflow = {}
    )
        : Plugin(std::move(publication.contract), std::move(publication.displayName), publication.publishedLimits)
        , m_compute(std::move(compute))
        , m_workflow(std::move(workflow))
    {
    }
    ExecutorOutcome Execute(const ExecutionRequest& request, const PluginExecutionContext& context) override
    {
        return m_compute->Execute(request, context);
    }
    ExecutorOutcome ExecuteWorkflow(const ExecutionRequest& request, const WorkflowContext& context) override
    {
        return m_workflow->ExecuteWorkflow(request, context);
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
    std::shared_ptr<PluginExecutor> m_compute;
    std::shared_ptr<PluginWorkflowExecutor> m_workflow;
};
inline PluginExecutionConfig Configuration(const PluginAdvertisement& publication)
{
    const auto advertisement = dcp::test::EnableAllOperations(publication);
    PluginExecutionConfig result;
    result.operations = advertisement.enabledOperations;
    result.maxActiveExecutions = advertisement.maxActiveExecutions;
    result.maxLiveSessions = advertisement.maxLiveSessions;
    result.maxQueuedTasks = advertisement.publishedLimits.maxQueuedTasks;
    result.maxQueuedInputBytes = advertisement.publishedLimits.maxQueuedInputBytes;
    return result;
}
}  // namespace dcp::plugin::test_fixture
#endif
