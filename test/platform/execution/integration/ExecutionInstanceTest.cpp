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
    execution_contract::ExecutionOutcome Execute(const plugin::ExecutionRequest&, const plugin::PluginExecutionContext&)
        override
    {
        ++calls;
        return execution_contract::ExecutionOutcome::Succeeded("{}");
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
    const auto oldDescriptor = test::TestDescriptor();
    const auto newDescriptor = test::TestDescriptor(GetParam() ? "test.echo" : "test.other");
    const auto deadline = [] { return node_execution::TimePoint::clock::now() + std::chrono::seconds(2); };
    auto oldExecutor = std::make_unique<CountingExecutor>();
    plugin::PluginRuntime oldRuntime(
        std::move(oldExecutor), RuntimeOptions(test::kTestInstanceId), oldDescriptor, "old"
    );
    plugin::PluginRuntimeRpc oldPluginRpc(oldRuntime);
    auto oldPluginServer = std::make_unique<brpc::Server>();
    ASSERT_EQ(0, oldPluginServer->AddService(&oldPluginRpc, brpc::SERVER_DOESNT_OWN_SERVICE));
    ASSERT_EQ(0, oldPluginServer->Start("127.0.0.1:0", nullptr));
    const std::string pluginEndpoint = Endpoint(*oldPluginServer);

    PluginDirectory directory;
    PluginClient pluginClient;
    PluginService plugins(
        {}, directory,
        [&](node_execution::PluginTarget target, execution_contract::ExecutionInvocation invocation,
            node_execution::TimePoint limit, execution_contract::ExecutionDone done) {
            pluginClient.ExecuteAsync(std::move(target), std::move(invocation), limit, std::move(done));
        }
    );
    node_execution::RegisterPluginCommand registration;
    registration.descriptor = oldDescriptor;
    registration.instanceName = "old";
    registration.instanceId = oldRuntime.InstanceId();
    registration.rpcEndpoint = pluginEndpoint;
    ASSERT_TRUE(plugins.ReplaceVerified(registration).IsSuccess());
    NodeExecutionService tasks({}, plugins);
    ASSERT_TRUE(tasks.Start());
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
            test::TestInvocation(), deadline()
        )
            .Code()
    );

    oldPluginServer->Stop(0);
    oldPluginServer->Join();
    oldPluginServer.reset();
    oldRuntime.Stop();
    auto newExecutor = std::make_unique<CountingExecutor>();
    auto* observer = newExecutor.get();
    plugin::PluginRuntime newRuntime(
        std::move(newExecutor), RuntimeOptions(test::kReplacementInstanceId), newDescriptor, "new"
    );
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
            plugins, node_execution::PluginTarget{test::kTestInstanceId, pluginEndpoint, oldDescriptor},
            test::TestInvocation(), deadline()
        )
            .Code()
    );
    registration.descriptor = newDescriptor;
    registration.instanceId = newRuntime.InstanceId();
    ASSERT_TRUE(plugins.ReplaceVerified(registration).IsSuccess());
    const auto selection = test::TestSelection(newDescriptor.pluginId);

    EXPECT_EQ(
        execution_contract::ExecutionCode::kUnavailable,
        test::Execute(
            plugins, node_execution::PluginTarget{test::kTestInstanceId, pluginEndpoint, oldDescriptor},
            test::TestInvocation(), deadline()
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
    NodeExecutionRpc newWorkerRpc(tasks, newWorkerId);
    newWorkerRpc.SetReady(true);
    brpc::Server newWorkerServer;
    ASSERT_EQ(0, newWorkerServer.AddService(&newWorkerRpc, brpc::SERVER_DOESNT_OWN_SERVICE));
    ASSERT_EQ(0, newWorkerServer.Start(nodeEndpoint.c_str(), nullptr));
    EXPECT_EQ(
        execution_contract::ExecutionCode::kInstanceMismatch,
        test::Execute(
            workerClient,
            NodeDispatchTarget{nodeEndpoint, oldWorkerId, newDescriptor, registration.instanceId, pluginEndpoint},
            test::TestInvocation("{}", newDescriptor.pluginId), deadline()
        )
            .Code()
    );
    EXPECT_EQ(0, observer->calls.load());
    EXPECT_EQ(
        execution_contract::ExecutionCode::kSucceeded,
        test::Execute(
            workerClient,
            NodeDispatchTarget{nodeEndpoint, newWorkerId, newDescriptor, registration.instanceId, pluginEndpoint},
            test::TestInvocation("{}", newDescriptor.pluginId), deadline()
        )
            .Code()
    );
    EXPECT_EQ(1, observer->calls.load());
    newWorkerServer.Stop(0);
    newWorkerServer.Join();
    tasks.Stop();
    newPluginServer.Stop(0);
    newPluginServer.Join();
}

INSTANTIATE_TEST_SUITE_P(SameAndDifferentPluginId, ExecutionInstanceTest, ::testing::Values(true, false));

}  // namespace
}  // namespace dcp
