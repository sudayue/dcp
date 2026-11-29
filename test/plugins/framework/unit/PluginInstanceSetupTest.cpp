#include <stdexcept>
#include <type_traits>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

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
    const auto advertisement = setup.execution.Advertise(plugin);
    EXPECT_EQ(setup.instanceId, test::kTestInstanceId);
    EXPECT_EQ(setup.instanceName, publication.contract.release.pluginId);
    EXPECT_EQ(advertisement.publishedLimits.maxActiveExecutions, 4U);
    EXPECT_EQ(setup.execution.author.maxActiveExecutions, 2U);
    EXPECT_EQ(advertisement.maxActiveExecutions, 2U);
    EXPECT_EQ(advertisement.maxLiveSessions, options.maxLiveSessions);
    ASSERT_EQ(setup.execution.author.operations.size(), 1U);
    EXPECT_EQ(setup.execution.author.operations.front().maxInputBytes, 512U);
    EXPECT_EQ(setup.execution.author.operations.front().maxResultBytes, 256U);
}

TEST(PluginInstanceSetupTest, DescriptionKeepsEveryEffectiveOperationAndAggregatesTheirMaximum)
{
    auto publication = test::TestDescriptor();
    auto second = publication.contract.operations.front();
    second.name = "echo.second";
    publication.contract.operations.push_back(second);
    test_fixture::PluginEntity plugin(publication);
    PluginProcessOptions options;
    options.operationLimits = {{publication.contract.operations.front(), 8, 16}, {second, 32, 64}};
    const auto setup = PreparePluginInstance(plugin, options, test::kTestInstanceId);
    const auto description = DescribePluginInstance(plugin, options, setup);
    ASSERT_EQ(description.at("effective_operations").size(), 2U);
    EXPECT_EQ(description.at("effective_operations").at(0).at("max_input_size"), 8);
    EXPECT_EQ(description.at("effective_operations").at(0).at("max_result_size"), 16);
    EXPECT_EQ(description.at("effective_operations").at(1).at("name"), second.name);
    EXPECT_EQ(description.at("limits").at("max_input_size"), 32);
    EXPECT_EQ(description.at("limits").at("max_result_size"), 64);
    EXPECT_EQ(description.at("max_result_size"), 64);
    options.enabledOperations = {second.name, publication.contract.operations.front().name};
    const auto reversed = DescribePluginInstance(plugin, options, PreparePluginInstance(plugin, options, {}));
    EXPECT_EQ(reversed.at("limits"), description.at("limits"));
}

TEST(PluginInstanceSetupTest, InspectionReportsCompatibilityWithoutCreatingRuntimeInstance)
{
    const auto publication = test::TestDescriptor();
    test_fixture::PluginEntity plugin(publication);
    const PluginProcessOptions options;
    const auto description = DescribePluginInstance(plugin, options, PreparePluginInstance(plugin, options, {}));
    EXPECT_FALSE(description.contains("instance_id"));
    const auto& compatibility = description.at("runtime_compatibility");
    ASSERT_EQ(compatibility.size(), 4U);
    EXPECT_FALSE(compatibility.at("dcp_version").get<std::string>().empty());
    EXPECT_TRUE(compatibility.at("rpc_version").is_number_unsigned());
    EXPECT_GT(compatibility.at("rpc_version").get<unsigned int>(), 0U);
    EXPECT_EQ(compatibility.at("system"), "Linux");
    EXPECT_TRUE(compatibility.at("arch") == "x86_64" || compatibility.at("arch") == "aarch64");
}

TEST(PluginInstanceSetupTest, EnabledSubsetKeepsTheIndependentSessionLimit)
{
    auto publication = test::TestDescriptor();
    publication.publishedLimits.maxQueuedTasks = 2;
    auto workflow = publication.contract.operations.front();
    workflow.name = "echo.workflow";
    publication.contract.operations.push_back(workflow);
    test_fixture::PluginEntity plugin(publication);
    PluginProcessOptions options;
    options.enabledOperations = {"echo.copy"};
    options.maxLiveSessions = 48;
    const auto setup = PreparePluginInstance(plugin, options, test::kTestInstanceId);
    EXPECT_NE(setup.execution.author.FindOperation("echo.copy"), nullptr);
    EXPECT_EQ(setup.execution.author.FindOperation("echo.workflow"), nullptr);
    EXPECT_EQ(setup.execution.maxLiveSessions, 48U);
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

TEST(PluginInstanceSetupTest, DeploymentEndpointDoesNotChangeTheLogicalSessionLimit)
{
    auto publication = test::TestDescriptor();
    test_fixture::PluginEntity plugin(publication);
    PluginProcessOptions options;
    options.maxLiveSessions = 48;
    EXPECT_EQ(PreparePluginInstance(plugin, options, test::kTestInstanceId).execution.maxLiveSessions, 48U);
    options.platformEndpoint = "127.0.0.1:9000";
    const auto setup = PreparePluginInstance(plugin, options, test::kTestInstanceId);
    EXPECT_EQ(setup.execution.maxLiveSessions, 48U);
}

class UnifiedPlugin final : public Plugin
{
public:
    explicit UnifiedPlugin(const PluginAdvertisement& publication)
        : Plugin(publication.contract, publication.displayName, publication.publishedLimits)
    {
    }
    ExecutorOutcome Execute(const ExecutionRequest&, const PluginExecutionContext&) override
    {
        return ExecutorOutcome::Succeeded("{}");
    }
};
TEST(PluginInstanceSetupTest, CompletePublicationUsesOneExecutionContractWithDisabledOperations)
{
    auto publication = test::TestDescriptor();
    auto workflow = publication.contract.operations.front();
    workflow.name = "echo.workflow";
    publication.contract.operations.push_back(workflow);
    UnifiedPlugin plugin(publication);
    PluginProcessOptions options;
    options.enabledOperations = {"echo.copy"};
    const auto setup = PreparePluginInstance(plugin, options, test::kTestInstanceId);
    EXPECT_EQ(setup.execution.author.operations.size(), 1U);
    EXPECT_EQ(plugin.Contract().operations.size(), 2U);
    EXPECT_TRUE(plugin.Execute({}, {}).IsSucceeded());
}

class MissingExecutionPlugin : public test_fixture::TestPlugin
{
};
static_assert(std::is_abstract_v<MissingExecutionPlugin>, "插件必须实现唯一执行入口才能实例化");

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
    EXPECT_FALSE(setup.execution.Validate(plugin));
}
}  // namespace
}  // namespace dcp::plugin
