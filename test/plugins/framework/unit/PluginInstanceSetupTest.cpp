#include <memory>
#include <stdexcept>

#include <gtest/gtest.h>

#include "../PluginTestFixture.h"
#include "plugins/framework/application/PluginInstanceSetup.h"
#include "support/ExecutionFixture.h"

namespace dcp::plugin {
namespace {
TEST(PluginInstanceSetupTest, FreezesEffectiveLimitsAndAdvertisesTheSmallerOperationCapacity)
{
    auto publication = test::TestDescriptor();
    publication.publishedLimits = {4, 8, 4096, 1024, 2048};
    test_fixture::PluginEntity plugin(publication);
    PluginProcessOptions options;
    options.maxRunning = 2;
    options.maxInputSize = 512;
    options.maxResultSize = 1024;
    options.operationLimits = {{publication.contract.operations.front(), 768, 256}};
    const auto setup = PreparePluginInstance(plugin, options, test::kTestInstanceId);
    const auto advertisement = plugin.Advertise(setup.execution);
    EXPECT_EQ(setup.instanceId, test::kTestInstanceId);
    EXPECT_EQ(setup.instanceName, publication.contract.release.pluginId);
    EXPECT_EQ(advertisement.publishedLimits.maxActiveExecutions, 4U);
    EXPECT_EQ(setup.execution.maxActiveExecutions, 2U);
    EXPECT_EQ(advertisement.maxActiveExecutions, 2U);
    EXPECT_EQ(advertisement.maxLiveSessions, 10U);
    ASSERT_EQ(setup.execution.operations.size(), 1U);
    EXPECT_EQ(setup.execution.operations.front().maxInputBytes, 512U);
    EXPECT_EQ(setup.execution.operations.front().maxResultBytes, 256U);
}

TEST(PluginInstanceSetupTest, DisabledWorkflowDoesNotRequireConnectionOrSpendWorkflowWindow)
{
    auto publication = test::TestDescriptor();
    publication.publishedLimits.maxQueuedTasks = 2;
    auto workflow = publication.contract.operations.front();
    workflow.name = "echo.workflow";
    workflow.kind = PluginOperationKind::kWorkflow;
    publication.contract.operations.push_back(workflow);
    test_fixture::PluginEntity plugin(publication);
    PluginProcessOptions options;
    options.enabledOperations = {"echo.copy"};
    options.maxLiveSessions = 48;
    const auto setup = PreparePluginInstance(plugin, options, test::kTestInstanceId);
    EXPECT_TRUE(setup.execution.Enables(PluginOperationKind::kCompute));
    EXPECT_FALSE(setup.execution.Enables(PluginOperationKind::kWorkflow));
    EXPECT_EQ(setup.execution.maxLiveSessions, 3U);
    EXPECT_EQ(plugin.Contract().operations.size(), 2U);
}

TEST(PluginInstanceSetupTest, RejectsCapacityExpansionBeforeAnyResourceIsCreated)
{
    const auto publication = test::TestDescriptor();
    test_fixture::PluginEntity plugin(publication);
    PluginProcessOptions options;
    options.maxRunning = publication.publishedLimits.maxActiveExecutions + 1;
    EXPECT_THROW(PreparePluginInstance(plugin, options, test::kTestInstanceId), std::invalid_argument);
    options.maxRunning.reset();
    auto unknown = publication.contract.operations.front();
    unknown.name = "unknown.operation";
    options.operationLimits = {{unknown, 1, 1}};
    EXPECT_THROW(PreparePluginInstance(plugin, options, test::kTestInstanceId), std::invalid_argument);
}

TEST(PluginInstanceSetupTest, WorkflowRequiresNodeConnectionAndKeepsItsLogicalSessionLimit)
{
    auto publication = test::TestDescriptor();
    publication.contract.operations.front().kind = PluginOperationKind::kWorkflow;
    test_fixture::PluginEntity plugin(publication);
    PluginProcessOptions options;
    options.maxLiveSessions = 48;
    EXPECT_THROW(PreparePluginInstance(plugin, options, test::kTestInstanceId), std::invalid_argument);
    options.platformEndpoint = "127.0.0.1:9000";
    const auto setup = PreparePluginInstance(plugin, options, test::kTestInstanceId);
    EXPECT_EQ(setup.execution.maxLiveSessions, 48U);
}

class MissingInterfacePlugin final : public Plugin, public PluginExecutor
{
public:
    explicit MissingInterfacePlugin(const PluginAdvertisement& publication)
        : Plugin(publication.contract, publication.displayName, publication.publishedLimits)
    {
    }
    ExecutorOutcome Execute(const ExecutionRequest&, const PluginExecutionContext&) override
    {
        return ExecutorOutcome::Succeeded("{}");
    }
};
TEST(PluginInstanceSetupTest, CompletePublicationRequiresItsInterfaceEvenWhenOperationIsDisabled)
{
    auto publication = test::TestDescriptor();
    auto workflow = publication.contract.operations.front();
    workflow.name = "echo.workflow";
    workflow.kind = PluginOperationKind::kWorkflow;
    publication.contract.operations.push_back(workflow);
    MissingInterfacePlugin plugin(publication);
    PluginProcessOptions options;
    options.enabledOperations = {"echo.copy"};
    EXPECT_THROW(PreparePluginInstance(plugin, options, test::kTestInstanceId), std::invalid_argument);
}

TEST(PluginInstanceSetupTest, EmptyDisplayNameAndDisabledQueueByteBudgetRemainValid)
{
    auto publication = test::TestDescriptor();
    publication.displayName.clear();
    test_fixture::PluginEntity plugin(publication);
    PluginProcessOptions options;
    options.maxQueued = 0;
    const auto setup = PreparePluginInstance(plugin, options, test::kTestInstanceId);
    EXPECT_TRUE(plugin.DisplayName().empty());
    EXPECT_EQ(setup.execution.maxQueuedTasks, 0U);
    EXPECT_EQ(setup.execution.maxQueuedInputBytes, publication.publishedLimits.maxQueuedInputBytes);
    EXPECT_FALSE(plugin.ValidateConfiguration(setup.execution));
}
}  // namespace
}  // namespace dcp::plugin
