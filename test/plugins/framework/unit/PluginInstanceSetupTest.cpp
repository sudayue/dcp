#include <limits>
#include <memory>
#include <stdexcept>
#include <type_traits>

#include <gtest/gtest.h>

#include "../PluginTestFixture.h"
#include "infra/memory/MemoryBudget.h"
#include "plugins/framework/application/PluginInstanceSetup.h"
#include "support/ExecutionFixture.h"

namespace dcp::plugin {
namespace {
TEST(PluginInstanceSetupTest, FreezesOneMaximumTaskAndCommunicationReserveInTheSharedBudget)
{
    auto publication = test::TestDescriptor();
    publication.publishedLimits = {1, 8, 4096, 1024, 2048};
    test_fixture::PluginEntity plugin(publication);
    PluginProcessOptions options;
    options.memoryMaxBytes = 32 * 1024 * 1024;
    options.managedMemoryBytes = 16 * 1024 * 1024;
    options.workingMemoryBytes = 2 * 1024 * 1024;
    auto first = PreparePluginInstance(plugin, options, test::kTestInstanceId);
    ASSERT_TRUE(first.execution.memoryBudget);
    EXPECT_EQ(first.execution.memoryBudget->Snapshot().protectedBytes, 6U * 1024 * 1024 + 1024 + 2 * 2048);
    options.memoryBudget = first.execution.memoryBudget;
    auto next = PreparePluginInstance(plugin, options, test::kTestInstanceId);
    EXPECT_EQ(next.execution.memoryBudget, first.execution.memoryBudget);
    options.managedMemoryBytes = 6 * 1024 * 1024;
    EXPECT_THROW(PreparePluginInstance(plugin, options, test::kTestInstanceId), std::invalid_argument);
    options.managedMemoryBytes = 16 * 1024 * 1024;
    options.memoryBudget = std::make_shared<memory::MemoryBudget>(options.managedMemoryBytes);
    EXPECT_THROW(PreparePluginInstance(plugin, options, test::kTestInstanceId), std::invalid_argument);
}

TEST(PluginInstanceSetupTest, ReservesAllConcurrentEnvelopesAndRejectsInsufficientMemory)
{
    auto publication = test::TestDescriptor();
    publication.publishedLimits = {8, 8, 4096, 1024, 2048};
    test_fixture::PluginEntity plugin(publication);
    PluginProcessOptions options;
    options.memoryMaxBytes = 4ULL * 1024 * 1024 * 1024;
    options.managedMemoryBytes = 3ULL * 1024 * 1024 * 1024;
    options.workingMemoryBytes = 256 * 1024 * 1024;
    options.workingMemoryIncludesInputAndResult = true;
    const auto setup = PreparePluginInstance(plugin, options, test::kTestInstanceId);
    EXPECT_EQ(setup.execution.maxActiveExecutions, 8U);
    EXPECT_EQ(setup.execution.memoryBudget->Snapshot().protectedBytes, 2052ULL * 1024 * 1024);
    options.managedMemoryBytes = 512 * 1024 * 1024;
    EXPECT_THROW(PreparePluginInstance(plugin, options, test::kTestInstanceId), std::invalid_argument);
    options.maxRunning = 1;
    EXPECT_NO_THROW(PreparePluginInstance(plugin, options, test::kTestInstanceId));
    options.maxRunning.reset();
    options.managedMemoryBytes = options.memoryMaxBytes = std::numeric_limits<std::size_t>::max();
    options.workingMemoryBytes = std::numeric_limits<std::size_t>::max() / 8 + 1;
    EXPECT_THROW(PreparePluginInstance(plugin, options, test::kTestInstanceId), std::invalid_argument);
}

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
    EXPECT_EQ(advertisement.maxLiveSessions, options.maxLiveSessions);
    ASSERT_EQ(setup.execution.operations.size(), 1U);
    EXPECT_EQ(setup.execution.operations.front().maxInputBytes, 512U);
    EXPECT_EQ(setup.execution.operations.front().maxResultBytes, 256U);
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
    EXPECT_NE(setup.execution.FindOperation("echo.copy"), nullptr);
    EXPECT_EQ(setup.execution.FindOperation("echo.workflow"), nullptr);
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
    EXPECT_EQ(setup.execution.operations.size(), 1U);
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
    EXPECT_FALSE(plugin.ValidateConfiguration(setup.execution));
}
}  // namespace
}  // namespace dcp::plugin
