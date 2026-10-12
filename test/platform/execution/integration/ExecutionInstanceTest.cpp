/** @brief 两级真实端口复用时的发布与订阅实例隔离测试。 */
#include <atomic>
#include <chrono>
#include <filesystem>
#include <future>
#include <memory>
#include <string>
#include <thread>

#include <brpc/channel.h>
#include <brpc/controller.h>
#include <brpc/server.h>
#include <gtest/gtest.h>

#include "execution/ExecutionControlClient.h"
#include "execution/NodeExecutionRpc.h"
#include "execution/NodeExecutionService.h"
#include "execution/PluginClient.h"
#include "execution/PluginInvocationRpc.h"
#include "execution/PluginRegistrationRpc.h"
#include "infra/identity/Uuid.h"
#include "job/NodeExecutionClient.h"
#include "plugin_runtime_v9.pb.h"
#include "plugins/framework/application/PluginHostApp.h"
#include "support/ExecutionFixture.h"
#include "support/InvocationTestSupport.h"
#include "support/PluginCapabilitiesTestSupport.h"
#include "support/PortUtils.h"

namespace dcp {
namespace {
using namespace std::chrono_literals;
using execution_contract::ExecutionCode;
class CountingExecutor final : public plugin::PluginExecutor
{
public:
    explicit CountingExecutor(std::atomic<int>& calls)
        : m_calls(calls)
    {
    }
    plugin::ExecutorOutcome Execute(const plugin::ExecutionRequest&, const plugin::PluginExecutionContext&) override
    {
        ++m_calls;
        return plugin::ExecutorOutcome::Succeeded("{}");
    }

private:
    std::atomic<int>& m_calls;
};

class NativeNode
{
public:
    NativeNode(std::string id, const std::string& endpoint)
        : id(std::move(id))
        , plugins({}, directory)
        , tasks({}, plugins)
        , registration(plugins, [this](const auto& address) { return probe.Probe(address); })
        , rpc(tasks, this->id)
        , invocation(
              tasks, this->id, 1024 * 1024, {}, {},
              [this](const auto& task, const auto& instance, auto& controller) {
                  return rpc.ConnectInput(task, instance, controller);
              }
          )
    {
        tasks.ConfigureTasks(
            this->id, [this] { return control; },
            [](auto&) { return std::optional<execution_contract::ExecutionOutcome>{}; }
        );
        tasks.ConfigureLifecycle(
            [](const auto& token, const auto& task) {
                return ExecutionControlClient(token.rpcEndpoint, ExecutionControlDestination::kPlugin)
                    .Query(task, token.instanceId);
            },
            [](const auto& token, const auto& task, auto reason) {
                return ExecutionControlClient(token.rpcEndpoint, ExecutionControlDestination::kPlugin)
                    .Cancel(task, reason, token.instanceId);
            },
            [](const auto&, const auto&) { return true; }
        );
        EXPECT_TRUE(plugins.Start());
        EXPECT_TRUE(tasks.Start());
        EXPECT_EQ(server.AddService(&registration, brpc::SERVER_DOESNT_OWN_SERVICE), 0);
        EXPECT_EQ(server.AddService(&rpc, brpc::SERVER_DOESNT_OWN_SERVICE), 0);
        EXPECT_EQ(server.AddService(&invocation, brpc::SERVER_DOESNT_OWN_SERVICE), 0);
        EXPECT_EQ(server.Start(endpoint.c_str(), nullptr), 0);
        rpc.SetReady(true);
    }
    ~NativeNode()
    {
        tasks.Close();
        rpc.CloseStreams();
        invocation.CloseStreams();
        EXPECT_TRUE(tasks.Stop());
        server.Stop(0);
        server.Join();
        plugins.Stop();
    }
    std::string id;
    std::string control = GenerateUuidV4();
    PluginDirectory directory;
    PluginClient probe;
    PluginService plugins;
    NodeExecutionService tasks;
    PluginRegistrationRpc registration;
    NodeExecutionRpc rpc;
    PluginInvocationRpc invocation;
    brpc::Server server;
};

class ExecutionInstanceTest : public ::testing::TestWithParam<bool>
{
};
TEST_P(ExecutionInstanceTest, ReusedWorkerAndPluginPortsCannotExecuteStaleTargets)
{
    const auto filesDirectory = std::filesystem::temp_directory_path() / ("dcp-instance-" + GenerateUuidV4());
    storage::FileStoreOptions filesOptions;
    filesOptions.directory = filesDirectory / "source";
    filesOptions.minFreeBytes = 0;
    auto files = std::make_shared<storage::FileStore>(filesOptions);
    TaskStream streams(TaskStreamOptions{files});
    NodeExecutionClient client;
    const auto nodeEndpoint = "127.0.0.1:" + std::to_string(test::AllocateAvailablePort());
    const auto pluginEndpoint = "127.0.0.1:" + std::to_string(test::AllocateAvailablePort());
    const auto oldNodeId = GenerateUuidV4();
    auto node = std::make_unique<NativeNode>(oldNodeId, nodeEndpoint);
    auto descriptor = test::TestDescriptor();
    std::atomic<int> calls{0};
    const auto host = [&](const PluginDefinition& definition) {
        plugin::PluginProcessOptions options;
        options.listenEndpoint = pluginEndpoint;
        options.advertiseEndpoint = pluginEndpoint;
        options.platformEndpoint = nodeEndpoint;
        options.instanceName = "端口复用测试";
        options.heartbeatInterval = 20ms;
        options.executionTimeout = 0ms;
        options.payloadDirectory = filesDirectory / "plugin";
        return std::make_unique<plugin::PluginHostApp>(options, [definition, &calls](std::string&) {
            return plugin::LoadedPlugin{test::Definition(definition), std::make_unique<CountingExecutor>(calls)};
        });
    };
    const auto waitForSubscription = [&](const std::string& instanceId) {
        brpc::Channel channel;
        brpc::ChannelOptions options;
        options.timeout_ms = 100;
        options.max_retry = 0;
        if (channel.Init(pluginEndpoint.c_str(), &options) != 0) {
            return false;
        }
        plugin::v9::PluginRuntimeService_Stub stub(&channel);
        const auto deadline = std::chrono::steady_clock::now() + 5s;
        std::string diagnostic;
        while (std::chrono::steady_clock::now() < deadline) {
            brpc::Controller controller;
            plugin::v9::ProbeRequest request;
            request.set_protocol_version(9);
            plugin::v9::ProbeResponse response;
            stub.Probe(&controller, &request, &response, nullptr);
            if (!controller.Failed() && response.protocol_version() == 9 && response.instance_id() == instanceId &&
                response.fetching_task() && node->plugins.IsCurrent({pluginEndpoint, instanceId})) {
                return true;
            }
            diagnostic = controller.Failed() ? controller.ErrorText() : "新宿主尚未确认登记并开始领取";
            std::this_thread::sleep_for(10ms);
        }
        ADD_FAILURE() << diagnostic;
        return false;
    };
    const auto publish = [&](const std::string& expectedNode, const std::string& expectedPlugin,
                             const PluginDefinition& definition) {
        auto value = test::TestInvocation("{}", definition.release.pluginId);
        value.target = definition.release;
        const auto root = GenerateUuidV4();
        value.binding = {root, root, node->control, node->id, expectedPlugin};
        auto metadata = test::Authorization(value);
        metadata.requesterInstanceId = node->control;
        auto completed = std::make_shared<std::promise<TaskOutcome>>();
        auto result = completed->get_future();
        client.ExecuteTaskAsync(
            {nodeEndpoint, expectedNode, definition, expectedPlugin, pluginEndpoint}, metadata,
            payload::Payload(std::string("{}")), std::chrono::steady_clock::now() + 2s, streams, {},
            [completed](TaskOutcome outcome) { completed->set_value(std::move(outcome)); }
        );
        EXPECT_EQ(result.wait_for(3s), std::future_status::ready);
        return result.get();
    };
    std::string error;
    auto app = host(descriptor);
    ASSERT_TRUE(app->Start(error)) << error;
    const auto oldStatus = app->Status();
    if (!oldStatus) {
        FAIL() << "原宿主未提供已启动实例";
        return;
    }
    const auto oldPluginId = oldStatus->instanceId;
    ASSERT_TRUE(waitForSubscription(oldPluginId));
    const auto initial = publish(oldNodeId, oldPluginId, descriptor);
    EXPECT_EQ(initial.Code(), ExecutionCode::kSucceeded) << initial.message;
    EXPECT_TRUE(app->Stop());
    app.reset();
    node.reset();
    node = std::make_unique<NativeNode>(GenerateUuidV4(), nodeEndpoint);
    if (!GetParam()) {
        descriptor = test::TestDescriptor("test.other");
    }
    app = host(descriptor);
    ASSERT_TRUE(app->Start(error)) << error;
    const auto newStatus = app->Status();
    if (!newStatus) {
        FAIL() << "新宿主未提供已启动实例";
        return;
    }
    const auto newPluginId = newStatus->instanceId;
    ASSERT_TRUE(waitForSubscription(newPluginId));
    calls = 0;
    EXPECT_NE(newPluginId, oldPluginId);
    const auto wrongNode = publish(oldNodeId, newPluginId, descriptor);
    EXPECT_EQ(wrongNode.Code(), ExecutionCode::kInstanceMismatch) << wrongNode.message;
    const auto stalePlugin = publish(node->id, oldPluginId, test::TestDescriptor());
    EXPECT_EQ(stalePlugin.Code(), ExecutionCode::kNotFound) << stalePlugin.message;
    EXPECT_EQ(calls.load(), 0);
    const auto current = publish(node->id, newPluginId, descriptor);
    EXPECT_EQ(current.Code(), ExecutionCode::kSucceeded) << current.message;
    EXPECT_EQ(calls.load(), 1);
    EXPECT_TRUE(app->Stop());
    app.reset();
    node.reset();
    streams.Close();
    EXPECT_TRUE(streams.WaitDrained(2s));
    std::filesystem::remove_all(filesDirectory);
}
INSTANTIATE_TEST_SUITE_P(SameAndDifferentPluginId, ExecutionInstanceTest, ::testing::Values(true, false));
}  // namespace
}  // namespace dcp
