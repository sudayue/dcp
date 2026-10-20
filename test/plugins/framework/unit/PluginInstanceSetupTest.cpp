#include <stdexcept>

#include <gtest/gtest.h>

#include "plugins/framework/application/PluginInstanceSetup.h"
#include "support/ExecutionFixture.h"

namespace dcp::plugin {
namespace {
TEST(PluginInstanceSetupTest, FreezesEffectiveLimitsAndAdvertisesTheSmallerOperationCapacity)
{
    auto definition = test::TestDescriptor();
    definition.limits = {4, 8, 4096, 1024, 2048};
    PluginProcessOptions options;
    options.maxRunning = 2;
    options.maxInputSize = 512;
    options.maxResultSize = 1024;
    options.operationCapabilities = {{"echo.copy", 768, 256}};
    const auto setup = PreparePluginInstance(definition, options, test::kTestInstanceId);
    EXPECT_EQ(setup.instanceId, test::kTestInstanceId);
    EXPECT_EQ(setup.instanceName, definition.release.pluginId);
    EXPECT_EQ(setup.advertisement.definition.limits.maxRunning, 4U);
    EXPECT_EQ(setup.limits.maxRunning, 2U);
    EXPECT_EQ(setup.advertisement.capabilities.maxRunning, 2U);
    EXPECT_EQ(setup.advertisement.capabilities.maxLiveSessions, 10U);
    ASSERT_EQ(setup.advertisement.capabilities.enabledOperations.size(), 1U);
    EXPECT_EQ(setup.advertisement.capabilities.enabledOperations.front().maxInputSize, 512U);
    EXPECT_EQ(setup.advertisement.capabilities.enabledOperations.front().maxResultSize, 256U);
}

TEST(PluginInstanceSetupTest, DisabledWorkflowDoesNotRequireConnectionOrSpendWorkflowWindow)
{
    auto definition = test::TestDescriptor();
    definition.limits.maxQueued = 2;
    auto workflow = definition.operations.front();
    workflow.name = "echo.workflow";
    workflow.kind = PluginOperationKind::kWorkflow;
    definition.operations.push_back(workflow);
    PluginProcessOptions options;
    options.enabledOperations = {"echo.copy"};
    options.maxLiveSessions = 48;
    const auto configuration = PreparePluginInstance(definition, options, test::kTestInstanceId);
    EXPECT_TRUE(configuration.Enables(PluginOperationKind::kCompute));
    EXPECT_FALSE(configuration.Enables(PluginOperationKind::kWorkflow));
    EXPECT_EQ(configuration.advertisement.capabilities.maxLiveSessions, 3U);
    EXPECT_EQ(configuration.advertisement.definition.operations.size(), 2U);
}

TEST(PluginInstanceSetupTest, RejectsCapacityExpansionBeforeAnyResourceIsCreated)
{
    const auto definition = test::TestDescriptor();
    PluginProcessOptions options;
    options.maxRunning = definition.limits.maxRunning + 1;
    EXPECT_THROW(PreparePluginInstance(definition, options, test::kTestInstanceId), std::invalid_argument);
    options.maxRunning.reset();
    options.operationCapabilities = {{"unknown.operation", 1, 1}};
    EXPECT_THROW(PreparePluginInstance(definition, options, test::kTestInstanceId), std::invalid_argument);
}

TEST(PluginInstanceSetupTest, WorkflowRequiresNodeConnectionAndKeepsItsLogicalSessionLimit)
{
    auto definition = test::TestDescriptor();
    definition.operations.front().kind = PluginOperationKind::kWorkflow;
    PluginProcessOptions options;
    options.maxLiveSessions = 48;
    EXPECT_THROW(PreparePluginInstance(definition, options, test::kTestInstanceId), std::invalid_argument);
    options.platformEndpoint = "127.0.0.1:9000";
    const auto setup = PreparePluginInstance(definition, options, test::kTestInstanceId);
    EXPECT_EQ(setup.advertisement.capabilities.maxLiveSessions, 48U);
}
}  // namespace
}  // namespace dcp::plugin
