/** @brief 两级真实端口复用时的执行实例隔离测试 */
#include <atomic>
#include <chrono>
#include <memory>
#include <string>
#include <thread>

#include <brpc/server.h>
#include <gtest/gtest.h>

#include "Plugin/PluginClient.h"
#include "Plugin/PluginDirectory.h"
#include "Plugin/PluginService.h"
#include "Task/TaskService.h"
#include "Task/WorkerExecutionV2Rpc.h"
#include "Worker/WorkerClient.h"
#include "plugins/Core/PluginRuntime.h"
#include "plugins/Core/PluginRuntimeV2Adapter.h"
#include "../../support/AsyncExecution.h"

namespace dcp {
namespace {

class CountingExecutor final : public plugin::PluginExecutor
{
public:
    explicit CountingExecutor(int id) { m_identity = {{PluginType::kModel, "", id}, "隔离测试插件"}; }
    const plugin::PluginIdentity& Identity() const noexcept override { return m_identity; }
    plugin::PluginExecuteResult Execute(std::string_view) override
    {
        ++calls;
        return {true, "{}", {}};
    }
    std::atomic<int> calls{0};

private:
    plugin::PluginIdentity m_identity;
};

plugin::PluginRuntimeOptions RuntimeOptions(const std::string& instance)
{
    plugin::PluginRuntimeOptions options;
    options.instanceId = instance;
    return options;
}

std::string Endpoint(const brpc::Server& server)
{
    return "127.0.0.1:" + std::to_string(server.listen_address().port);
}

class ExecutionInstanceTest : public ::testing::TestWithParam<int>
{
};

TEST_P(ExecutionInstanceTest, ReusedWorkerAndPluginPortsCannotExecuteStaleTargets)
{
    auto oldExecutor = std::make_unique<CountingExecutor>(7);
    plugin::PluginRuntime oldRuntime(std::move(oldExecutor), RuntimeOptions("old-plugin"));
    plugin::PluginRuntimeV2Adapter oldPluginRpc(oldRuntime);
    auto oldPluginServer = std::make_unique<brpc::Server>();
    ASSERT_EQ(0, oldPluginServer->AddService(&oldPluginRpc, brpc::SERVER_DOESNT_OWN_SERVICE));
    ASSERT_EQ(0, oldPluginServer->Start("127.0.0.1:0", nullptr));
    const std::string pluginEndpoint = Endpoint(*oldPluginServer);

    PluginDirectory directory;
    PluginClient pluginClient;
    PluginService plugins(
        {}, directory, [&](worker::PluginTarget target, std::string payload, execution_contract::ExecutionDone done) {
            pluginClient.CalculateAsync(std::move(target), std::move(payload), std::move(done));
        });
    worker::RegisterPluginCommand registration;
    registration.identity = oldRuntime.Identity();
    registration.instanceId = oldRuntime.InstanceId();
    registration.rpcEndpoint = pluginEndpoint;
    ASSERT_TRUE(plugins.ReplaceVerified(registration).IsSuccess());
    TaskService tasks({}, plugins);
    ASSERT_TRUE(tasks.Start());
    WorkerExecutionV2Rpc oldWorkerRpc(&tasks, "old-worker");
    oldWorkerRpc.SetReady(true);
    auto oldWorkerServer = std::make_unique<brpc::Server>();
    ASSERT_EQ(0, oldWorkerServer->AddService(&oldWorkerRpc, brpc::SERVER_DOESNT_OWN_SERVICE));
    ASSERT_EQ(0, oldWorkerServer->Start("127.0.0.1:0", nullptr));
    const std::string workerEndpoint = Endpoint(*oldWorkerServer);
    WorkerClient workerClient;
    const auto originalRoute = *execution_contract::RouteKey::Parse("model/7");
    EXPECT_EQ(execution_contract::ExecutionCode::kSucceeded,
              test::Calculate(workerClient, WorkerDispatchTarget{workerEndpoint, "old-worker"},
                              execution_contract::ExecutionCommand{originalRoute, "{}"})
                  .Code());

    oldPluginServer->Stop(0);
    oldPluginServer->Join();
    oldPluginServer.reset();
    oldRuntime.Stop();
    auto newExecutor = std::make_unique<CountingExecutor>(GetParam());
    auto* observer = newExecutor.get();
    plugin::PluginRuntime newRuntime(std::move(newExecutor), RuntimeOptions("new-plugin"));
    plugin::PluginRuntimeV2Adapter newPluginRpc(newRuntime);
    brpc::Server newPluginServer;
    ASSERT_EQ(0, newPluginServer.AddService(&newPluginRpc, brpc::SERVER_DOESNT_OWN_SERVICE));
    ASSERT_EQ(0, newPluginServer.Start(pluginEndpoint.c_str(), nullptr));
    const auto probeDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    bool newPluginReady = false;
    do {
        const auto probe = pluginClient.Probe(pluginEndpoint);
        newPluginReady = probe.transportSucceeded && probe.instanceId == "new-plugin";
        if (newPluginReady) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    } while (std::chrono::steady_clock::now() < probeDeadline);
    ASSERT_TRUE(newPluginReady);
    // 旧进程彻底退出后，同端口新进程拒绝旧身份；目录按原目标清理，允许异 Key 接管。
    EXPECT_EQ(execution_contract::ExecutionCode::kUnavailable,
              test::Calculate(plugins, worker::PluginTarget{"old-plugin", pluginEndpoint}, "{}").Code());
    registration.identity = newRuntime.Identity();
    registration.instanceId = newRuntime.InstanceId();
    ASSERT_TRUE(plugins.ReplaceVerified(registration).IsSuccess());
    const std::string route = "model/" + std::to_string(GetParam());
    const auto parsedRoute = *execution_contract::RouteKey::Parse(route);

    EXPECT_EQ(execution_contract::ExecutionCode::kUnavailable,
              test::Calculate(plugins, worker::PluginTarget{"old-plugin", pluginEndpoint}, "{}").Code());
    ASSERT_TRUE(plugins.Select(parsedRoute).has_value());
    EXPECT_EQ("new-plugin", plugins.Select(parsedRoute)->instanceId);
    EXPECT_EQ(0, observer->calls.load());

    oldWorkerServer->Stop(0);
    oldWorkerServer->Join();
    oldWorkerServer.reset();
    WorkerExecutionV2Rpc newWorkerRpc(&tasks, "new-worker");
    newWorkerRpc.SetReady(true);
    brpc::Server newWorkerServer;
    ASSERT_EQ(0, newWorkerServer.AddService(&newWorkerRpc, brpc::SERVER_DOESNT_OWN_SERVICE));
    ASSERT_EQ(0, newWorkerServer.Start(workerEndpoint.c_str(), nullptr));
    EXPECT_EQ(execution_contract::ExecutionCode::kInstanceMismatch,
              test::Calculate(workerClient, WorkerDispatchTarget{workerEndpoint, "old-worker"},
                              execution_contract::ExecutionCommand{parsedRoute, "{}"})
                  .Code());
    EXPECT_EQ(0, observer->calls.load());
    EXPECT_EQ(execution_contract::ExecutionCode::kSucceeded,
              test::Calculate(workerClient, WorkerDispatchTarget{workerEndpoint, "new-worker"},
                              execution_contract::ExecutionCommand{parsedRoute, "{}"})
                  .Code());
    EXPECT_EQ(1, observer->calls.load());
    newWorkerServer.Stop(0);
    newWorkerServer.Join();
    tasks.Stop();
    newPluginServer.Stop(0);
    newPluginServer.Join();
}

INSTANTIATE_TEST_SUITE_P(SameAndDifferentPluginKey, ExecutionInstanceTest, ::testing::Values(7, 8));

}  // namespace
}  // namespace dcp
