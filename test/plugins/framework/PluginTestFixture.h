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
/** @brief 独立 Runtime 消费者显式装配许可响应；正式节点容量由节点集成测试验证。 */
inline void ConfigureActivity(PluginRuntimeOptions& options)
{
    struct Activities
    {
        std::mutex mutex;
        std::unordered_map<std::string, execution_contract::ExecutionActivityState> states;
    };
    const auto activities = std::make_shared<Activities>();
    options.acquireActivity = [activities](const auto& request) -> execution_contract::ExecutionActivityResult {
        std::lock_guard<std::mutex> lock(activities->mutex);
        auto& state = activities->states[request.execution.taskId];
        if (request.sequence > state.sequence) {
            state = {request.sequence, execution_contract::ExecutionActivityPhase::kAcquired};
        }
        return state;
    };
    options.queryActivity = [activities](const auto& request) -> execution_contract::ExecutionActivityResult {
        std::lock_guard<std::mutex> lock(activities->mutex);
        return activities->states.at(request.execution.taskId);
    };
    options.releaseActivity = [activities](const auto& request) -> execution_contract::ExecutionActivityResult {
        std::lock_guard<std::mutex> lock(activities->mutex);
        auto& state = activities->states[request.execution.taskId];
        if (request.sequence >= state.sequence) {
            state = {request.sequence, execution_contract::ExecutionActivityPhase::kReleased};
        }
        return state;
    };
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
