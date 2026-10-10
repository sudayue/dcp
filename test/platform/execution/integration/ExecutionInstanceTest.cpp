#include "support/PluginCapabilitiesTestSupport.h"
/** @brief 两级真实端口复用时的执行实例隔离测试 */
#include <atomic>
#include <chrono>
#include <memory>
#include <string>
#include <thread>

#include <brpc/server.h>
#include <gtest/gtest.h>

#include "execution/NodeExecutionRpc.h"
#include "execution/NodeExecutionService.h"
#include "execution/PluginClient.h"
#include "execution/PluginDirectory.h"
#include "execution/PluginService.h"
#include "infra/identity/Uuid.h"
#include "job/NodeExecutionClient.h"
#include "plugins/framework/execution/PluginRuntime.h"
#include "plugins/framework/execution/PluginRuntimeRpc.h"
#include "support/AsyncExecution.h"
#include "support/ExecutionFixture.h"

namespace dcp {
namespace {

class CountingExecutor final : public plugin::PluginExecutor
{
public:
    dcp::plugin::ExecutorOutcome Execute(const plugin::ExecutionRequest&, const plugin::PluginExecutionContext&)
        override
    {
        ++calls;
        return dcp::plugin::ExecutorOutcome::Succeeded("{}");
    }
    std::atomic<int> calls{0};
};

plugin::ComputeRuntimeOptions RuntimeOptions(const std::string& instance)
{
    plugin::ComputeRuntimeOptions options;
    options.instanceId = instance;
    return options;
}

std::string Endpoint(const brpc::Server& server)
{
    return "127.0.0.1:" + std::to_string(server.listen_address().port);
}

class ExecutionInstanceTest : public ::testing::TestWithParam<bool>
{
};

TEST_P(ExecutionInstanceTest, ReusedWorkerAndPluginPortsCannotExecuteStaleTargets)
{
    const auto oldWorkerId = GenerateUuidV4();
    const auto newWorkerId = GenerateUuidV4();
    auto currentNodeId = oldWorkerId;
    const auto controlId = GenerateUuidV4();
    const auto oldDescriptor = test::TestDescriptor();
    const auto newDescriptor = test::TestDescriptor(GetParam() ? "test.echo" : "test.other");
    const auto deadline = [] { return node_execution::TimePoint::clock::now() + std::chrono::seconds(2); };
    auto oldExecutor = std::make_unique<CountingExecutor>();
    plugin::PluginRuntime oldRuntime(
        std::move(oldExecutor), RuntimeOptions(test::kTestInstanceId), test::Definition(oldDescriptor), "old",
        [](execution_contract::ExecutionAuthorization&) -> std::optional<execution_contract::ExecutionOutcome> {
            return std::nullopt;
        }
    );
    auto* currentRuntime = &oldRuntime;
    plugin::PluginRuntimeRpc oldPluginRpc(oldRuntime);
    auto oldPluginServer = std::make_unique<brpc::Server>();
    ASSERT_EQ(0, oldPluginServer->AddService(&oldPluginRpc, brpc::SERVER_DOESNT_OWN_SERVICE));
    ASSERT_EQ(0, oldPluginServer->Start("127.0.0.1:0", nullptr));
    const std::string pluginEndpoint = Endpoint(*oldPluginServer);

    PluginDirectory directory;
    PluginClient pluginClient;
    PluginService plugins(
        {}, directory,
        [&](node_execution::PluginTarget target, execution_contract::BoundExecution invocation,
            node_execution::TimePoint limit, execution_contract::ExecutionDone done) {
            pluginClient.ExecuteAsync(std::move(target), std::move(invocation), limit, std::move(done));
        }
    );
    node_execution::RegisterPluginCommand registration;
    registration.descriptor = oldDescriptor;
    registration.instanceName = "old";
    registration.instanceId = oldRuntime.InstanceId();
    registration.rpcEndpoint = pluginEndpoint;
    ASSERT_TRUE(plugins.ReplaceVerified(test::EnabledRegistration(registration)).IsSuccess());
    NodeExecutionService tasks({}, plugins);
    tasks.ConfigureTasks(
        oldWorkerId, [controlId] { return controlId; },
        [](execution_contract::ExecutionAuthorization&) -> std::optional<execution_contract::ExecutionOutcome> {
            return std::nullopt;
        }
    );
    tasks.ConfigureLifecycle(
        [&currentRuntime](
            const node_execution::RuntimeToken& token, const std::string& taskId
        ) -> std::optional<execution_contract::ExecutionState> {
            if (token.instanceId == currentRuntime->InstanceId()) {
                return currentRuntime->Find(taskId);
            }
            return std::nullopt;
        },
        {}, [](const execution_contract::ExecutionState&, const std::string&) { return true; }
    );
    ASSERT_TRUE(tasks.Start());
    const auto bound = [&](std::string pluginId = "test.echo") {
        auto value = test::TestInvocation("{}", std::move(pluginId));
        const auto root = GenerateUuidV4();
        value.binding = {root, root, controlId, currentNodeId, currentRuntime->InstanceId()};
        return value;
    };
    NodeExecutionRpc oldWorkerRpc(tasks, oldWorkerId);
    oldWorkerRpc.SetReady(true);
    auto oldWorkerServer = std::make_unique<brpc::Server>();
    ASSERT_EQ(0, oldWorkerServer->AddService(&oldWorkerRpc, brpc::SERVER_DOESNT_OWN_SERVICE));
    ASSERT_EQ(0, oldWorkerServer->Start("127.0.0.1:0", nullptr));
    const std::string nodeEndpoint = Endpoint(*oldWorkerServer);
    NodeExecutionClient workerClient;
    EXPECT_EQ(
        execution_contract::ExecutionCode::kSucceeded,
        test::Execute(
            workerClient,
            NodeDispatchTarget{nodeEndpoint, oldWorkerId, oldDescriptor, registration.instanceId, pluginEndpoint},
            bound(), deadline()
        )
            .Code()
    );

    oldPluginServer->Stop(0);
    oldPluginServer->Join();
    oldPluginServer.reset();
    oldRuntime.Stop();
    const auto drainedDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (tasks.ActiveTaskCount() != 0 && std::chrono::steady_clock::now() < drainedDeadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    auto newExecutor = std::make_unique<CountingExecutor>();
    auto* observer = newExecutor.get();
    plugin::PluginRuntime newRuntime(
        std::move(newExecutor), RuntimeOptions(test::kReplacementInstanceId), test::Definition(newDescriptor), "new",
        [](execution_contract::ExecutionAuthorization&) -> std::optional<execution_contract::ExecutionOutcome> {
            return std::nullopt;
        }
    );
    currentRuntime = &newRuntime;
    currentNodeId = newWorkerId;
    plugin::PluginRuntimeRpc newPluginRpc(newRuntime);
    brpc::Server newPluginServer;
    ASSERT_EQ(0, newPluginServer.AddService(&newPluginRpc, brpc::SERVER_DOESNT_OWN_SERVICE));
    ASSERT_EQ(0, newPluginServer.Start(pluginEndpoint.c_str(), nullptr));
    const auto probeDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    bool newPluginReady = false;
    do {
        const auto probe = pluginClient.Probe(pluginEndpoint);
        newPluginReady = probe.transportSucceeded && probe.instanceId == test::kReplacementInstanceId;
        if (newPluginReady) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    } while (std::chrono::steady_clock::now() < probeDeadline);
    ASSERT_TRUE(newPluginReady);
    // 新进程拒绝旧实例；清理只针对原实例，允许同端口的新逻辑实现接管。
    EXPECT_EQ(
        execution_contract::ExecutionCode::kUnavailable,
        test::Execute(
            plugins, node_execution::PluginTarget{test::kTestInstanceId, pluginEndpoint, oldDescriptor}, bound(),
            deadline()
        )
            .Code()
    );
    registration.descriptor = newDescriptor;
    registration.instanceId = newRuntime.InstanceId();
    ASSERT_TRUE(plugins.ReplaceVerified(test::EnabledRegistration(registration)).IsSuccess());
    const auto selection = test::TestSelection(newDescriptor.release.pluginId);

    EXPECT_EQ(
        execution_contract::ExecutionCode::kUnavailable,
        test::Execute(
            plugins, node_execution::PluginTarget{test::kTestInstanceId, pluginEndpoint, oldDescriptor}, bound(),
            deadline()
        )
            .Code()
    );
    const auto selected = plugins.ReserveTarget(selection, 2, 64 * 1024 * 1024);
    if (!selected) {
        FAIL() << "新实例未进入实时选择目录";
        return;
    }
    EXPECT_EQ(test::kReplacementInstanceId, selected->Target().instanceId);
    EXPECT_EQ(0, observer->calls.load());

    oldWorkerServer->Stop(0);
    oldWorkerServer->Join();
    oldWorkerServer.reset();
    ASSERT_TRUE(tasks.Stop());
    NodeExecutionService newTasks({}, plugins);
    newTasks.ConfigureTasks(
        newWorkerId, [controlId] { return controlId; },
        [](execution_contract::ExecutionAuthorization&) -> std::optional<execution_contract::ExecutionOutcome> {
            return std::nullopt;
        }
    );
    newTasks.ConfigureLifecycle(
        [&newRuntime](const node_execution::RuntimeToken& token, const std::string& taskId) {
            return token.instanceId == newRuntime.InstanceId() ? newRuntime.Find(taskId) : std::nullopt;
        },
        {}, [](const execution_contract::ExecutionState&, const std::string&) { return true; }
    );
    ASSERT_TRUE(newTasks.Start());
    NodeExecutionRpc newWorkerRpc(newTasks, newWorkerId);
    newWorkerRpc.SetReady(true);
    brpc::Server newWorkerServer;
    ASSERT_EQ(0, newWorkerServer.AddService(&newWorkerRpc, brpc::SERVER_DOESNT_OWN_SERVICE));
    ASSERT_EQ(0, newWorkerServer.Start(nodeEndpoint.c_str(), nullptr));
    EXPECT_EQ(
        execution_contract::ExecutionCode::kInstanceMismatch,
        test::Execute(
            workerClient,
            NodeDispatchTarget{nodeEndpoint, oldWorkerId, newDescriptor, registration.instanceId, pluginEndpoint},
            bound(newDescriptor.release.pluginId), deadline()
        )
            .Code()
    );
    EXPECT_EQ(0, observer->calls.load());
    EXPECT_EQ(
        execution_contract::ExecutionCode::kSucceeded,
        test::Execute(
            workerClient,
            NodeDispatchTarget{nodeEndpoint, newWorkerId, newDescriptor, registration.instanceId, pluginEndpoint},
            bound(newDescriptor.release.pluginId), deadline()
        )
            .Code()
    );
    EXPECT_EQ(1, observer->calls.load());
    newWorkerServer.Stop(0);
    newWorkerServer.Join();
    newTasks.Stop();
    newPluginServer.Stop(0);
    newPluginServer.Join();
}

INSTANTIATE_TEST_SUITE_P(SameAndDifferentPluginId, ExecutionInstanceTest, ::testing::Values(true, false));

}  // namespace
}  // namespace dcp
