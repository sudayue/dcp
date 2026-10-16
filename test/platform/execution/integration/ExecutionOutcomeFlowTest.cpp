/** @brief Plugin 错误经正式 Worker、Master Job 到同步 HTTP 响应的纵向合同。 */
#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>

#include <brpc/closure_guard.h>
#include <brpc/controller.h>
#include <brpc/server.h>
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "HttpClient.h"
#include "application/PlatformApp.h"
#include "contracts/PluginContract.h"
#include "infra/identity/Uuid.h"
#include "plugins/framework/execution/PluginRuntime.h"
#include "plugins/framework/execution/PluginRuntimeRpc.h"
#include "plugins/framework/execution/PluginTaskRpcBinding.h"
#include "plugins/framework/execution/PluginTaskSubscription.h"
#include "plugins/framework/registration/PluginRegistrationClient.h"
#include "support/JobTestSupport.h"
#include "support/PluginAdvertisementTestSupport.h"
#include "support/PluginCapabilitiesTestSupport.h"
#include "support/PortUtils.h"
#include "task_lifecycle.pb.h"
#include "transport/ExecutionCodec.h"
#include "transport/TaskInvocationClient.h"
#include "transport/TaskStream.h"

namespace dcp {
namespace {
using namespace std::chrono_literals;
using Json = nlohmann::json;
using execution_contract::ExecutionCode;
struct ExecutionFlowScenario
{
    const char* name;
    ExecutionCode pluginCode;
    const char* expectedCode;
    bool removed = false;
    bool mayContinue = false;
    bool stopBeforeExecution = false;
    bool executorException = false;
    bool combined = false;
};
class FailingExecutor final : public plugin::PluginExecutor
{
public:
    FailingExecutor(const ExecutionFlowScenario& scenario, std::atomic<int>& calls)
        : m_scenario(scenario)
        , m_calls(calls)
    {
    }
    plugin::ExecutorOutcome Execute(const execution_contract::ExecutionRequest&, const plugin::PluginExecutionContext&)
        override
    {
        ++m_calls;
        if (m_scenario.executorException) {
            throw std::runtime_error("注入执行器异常");
        }
        return plugin::ExecutorOutcome::Failed(
            m_scenario.pluginCode, "注入算法错误", "独立诊断", 17, m_scenario.mayContinue
        );
    }

private:
    const ExecutionFlowScenario& m_scenario;
    std::atomic<int>& m_calls;
};

struct FailingPlugin
{
    std::shared_ptr<TaskStream> streams;
    std::shared_ptr<plugin::ExecutionTracker> tracker;
    std::shared_ptr<TaskInvocationClient> lifecycle;
    std::shared_ptr<plugin::PluginShutdown> shutdown = std::make_shared<plugin::PluginShutdown>();
    std::unique_ptr<plugin::PluginRuntime> runtime;
    std::unique_ptr<plugin::PluginRuntimeRpc> rpc;
    std::unique_ptr<plugin::PluginTaskSubscription> subscription;
    PluginDefinition descriptor = test::MakeJobDescriptor();
    std::string instanceId = GenerateUuidV4();
    ExecutionFlowScenario scenario{"ExecutionFailed", ExecutionCode::kExecutionFailed, "execution_failed"};
    std::atomic<int> calls{0};
};
class ExecutionOutcomeFlowTest : public ::testing::TestWithParam<ExecutionFlowScenario>
{
protected:
    void SetUp() override
    {
        m_directory = std::filesystem::temp_directory_path() / ("dcp-outcome-flow-" + GenerateUuidV4());
        PlatformOptions master;
        master.role = GetParam().combined ? PlatformRole::kCombined : PlatformRole::kControl;
        master.httpPort = test::AllocateAvailablePort();
        master.rpcEndpoint = "127.0.0.1:" + std::to_string(test::AllocateAvailablePort());
        master.projection.dbPath = m_directory / "runtime.db";
        master.results.directory = m_directory / "results";
        master.results.minFreeSize = 0;
        master.jobs.resultRetention = 1s;
        master.invocationTimeout = 2s;
        master.payloadDirectory = m_directory / "master-payload";
        m_master = std::make_unique<PlatformApp>(master);
        ASSERT_TRUE(m_master->Start());
        PlatformOptions worker;
        worker.role = PlatformRole::kExecution;
        worker.controlEndpoint = master.rpcEndpoint;
        worker.rpcEndpoint =
            GetParam().combined ? master.rpcEndpoint : "127.0.0.1:" + std::to_string(test::AllocateAvailablePort());
        worker.registration.heartbeatInterval = 50ms;
        worker.payloadDirectory = m_directory / "worker-payload";
        m_workerEndpoint = worker.rpcEndpoint;
        if (!GetParam().combined) {
            m_worker = std::make_unique<PlatformApp>(worker);
            ASSERT_TRUE(m_worker->Start());
        }
        m_client = std::make_unique<dcp::test::HttpClient>("127.0.0.1", master.httpPort);
        m_plugin.scenario = GetParam();
        storage::FileStoreOptions storage;
        storage.directory = m_directory / "plugin";
        storage.minFreeSize = 0;
        auto files = std::make_shared<storage::FileStore>(storage);
        m_plugin.streams = std::make_shared<TaskStream>(TaskStreamOptions{files});
        m_plugin.lifecycle = std::make_shared<TaskInvocationClient>(
            worker.rpcEndpoint, plugin::BindPluginTaskRpc(), m_plugin.instanceId
        );
        m_plugin.tracker = std::make_shared<plugin::ExecutionTracker>();
        m_plugin.tracker->SetExitReporter([client = m_plugin.lifecycle](auto state, const auto& node) {
            return client->Report(state, node);
        });
        const auto policy = test::EnabledCapabilities(m_plugin.descriptor);
        auto admission = std::make_shared<plugin::RuntimeAdmission>(policy.maxLiveSessions, 1024 * 1024);
        auto activity = std::make_shared<plugin::RuntimeActivity>(m_plugin.descriptor.limits.maxRunning);
        plugin::ComputeRuntimeOptions compute;
        compute.instanceId = m_plugin.instanceId;
        compute.maxRunning = m_plugin.descriptor.limits.maxRunning;
        compute.maxQueued = m_plugin.descriptor.limits.maxQueued;
        compute.maxQueuedSize = m_plugin.descriptor.limits.maxQueuedSize;
        compute.maxPayloadSize = m_plugin.descriptor.limits.maxInputSize;
        compute.maxResultSize = m_plugin.descriptor.limits.maxResultSize;
        compute.executionTimeout = 0ms;
        compute.shutdownTimeout = 1s;
        compute.activity = activity;
        compute.admission = admission;
        compute.shutdown = m_plugin.shutdown;
        plugin::PluginRuntimeOptions runtime;
        runtime.descriptor = m_plugin.descriptor;
        runtime.instanceId = m_plugin.instanceId;
        runtime.instanceName = "failure-test";
        runtime.policy = policy;
        runtime.executions = m_plugin.tracker;
        runtime.activity = activity;
        runtime.admission = admission;
        runtime.shutdown = m_plugin.shutdown;
        runtime.files = files;
        runtime.authorize = [client = m_plugin.lifecycle](auto& metadata) {
            return client->ClaimExecution(metadata, metadata.binding.nodeInstanceId);
        };
        m_plugin.runtime = std::make_unique<plugin::PluginRuntime>(
            std::make_unique<plugin::ComputeRuntime>(
                std::make_unique<FailingExecutor>(m_plugin.scenario, m_plugin.calls), compute
            ),
            nullptr, std::move(runtime)
        );
        m_plugin.rpc = std::make_unique<plugin::PluginRuntimeRpc>(*m_plugin.runtime);
        ASSERT_EQ(m_pluginServer.AddService(m_plugin.rpc.get(), brpc::SERVER_DOESNT_OWN_SERVICE), 0);
        ASSERT_EQ(m_pluginServer.Start("127.0.0.1:0", nullptr), 0);
        const auto endpoint = "127.0.0.1:" + std::to_string(m_pluginServer.listen_address().port);
        const PluginRegistrationClientOptions registration{worker.rpcEndpoint, 1000};
        const auto registered =
            PreparePluginRegistration(
                registration,
                {m_plugin.instanceId,
                 endpoint,
                 "failure-test",
                 {test::Definition(m_plugin.descriptor), dcp::test::EnabledCapabilities(m_plugin.descriptor)}}
            ).registerPlugin();
        ASSERT_TRUE(registered.accepted) << registered.message;
        ASSERT_TRUE(WaitDirectory(200));
        plugin::PluginTaskSubscriptionOptions subscription;
        subscription.platformEndpoint = worker.rpcEndpoint;
        subscription.pluginEndpoint = endpoint;
        subscription.instanceId = m_plugin.instanceId;
        subscription.maxLiveSessions = policy.maxLiveSessions;
        subscription.fetchWait = 50ms;
        subscription.retryBackoff = 2ms;
        subscription.rpcTimeout = 500ms;
        subscription.shutdown = m_plugin.shutdown;
        subscription.registered = [] { return true; };
        m_plugin.subscription = std::make_unique<plugin::PluginTaskSubscription>(
            *m_plugin.runtime, m_plugin.streams, std::move(subscription)
        );
        if (!m_plugin.scenario.stopBeforeExecution) {
            ASSERT_TRUE(m_plugin.subscription->Start());
        }
    }
    void TearDown() override
    {
        m_plugin.shutdown->Request(1s);
        const auto deadline = m_plugin.shutdown->Deadline();
        const auto remaining = [deadline] {
            return std::max(
                0ms, std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now())
            );
        };
        if (m_master) {
            m_master->Close();
        }
        if (m_plugin.subscription) {
            m_plugin.subscription->CloseFetch();
        }
        if (m_plugin.runtime) {
            m_plugin.runtime->RequestStop();
        }
        m_plugin.streams->Close();
        EXPECT_TRUE(m_plugin.streams->WaitDrained(remaining()));
        if (m_plugin.runtime) {
            EXPECT_TRUE(m_plugin.runtime->WaitStopped());
        }
        if (m_plugin.subscription) {
            EXPECT_TRUE(m_plugin.subscription->WaitDrained(remaining()));
        }
        m_pluginServer.Stop(0);
        m_pluginServer.Join();
        if (m_worker) {
            EXPECT_TRUE(m_worker->Stop());
        }
        if (m_master) {
            m_master->Stop();
        }
        m_client.reset();
        m_worker.reset();
        m_master.reset();
        m_plugin.subscription.reset();
        m_plugin.runtime.reset();
        m_plugin.rpc.reset();
        m_plugin.lifecycle.reset();
        m_plugin.tracker.reset();
        m_plugin.streams.reset();
        std::filesystem::remove_all(m_directory);
    }
    bool WaitDirectory(int expected)
    {
        const auto limit = std::chrono::steady_clock::now() + 3s;
        while (std::chrono::steady_clock::now() < limit) {
            const auto response = m_client->Request(brpc::HTTP_METHOD_GET, "/api/dcp/v4/plugins/test.binary");
            if (response.response && response.response->statusCode == expected) {
                return true;
            }
            std::this_thread::sleep_for(2ms);
        }
        return false;
    }
    std::filesystem::path m_directory;
    std::string m_workerEndpoint;
    FailingPlugin m_plugin;
    brpc::Server m_pluginServer;
    std::unique_ptr<PlatformApp> m_master;
    std::unique_ptr<PlatformApp> m_worker;
    std::unique_ptr<dcp::test::HttpClient> m_client;
};
TEST_P(ExecutionOutcomeFlowTest, FailureStatePreservesFactsAndOnlyInvalidatesFailedPluginInstance)
{
    const auto& scenario = GetParam();
    if (scenario.stopBeforeExecution) {
        m_pluginServer.Stop(0);
        m_pluginServer.Join();
    }
    const auto response = m_client->Request(
        brpc::HTTP_METHOD_POST, "/api/dcp/v4/plugins/test.binary/calculate", "input", "application/x-protobuf"
    );
    ASSERT_TRUE(response.response) << response.transportError;
    int expectedStatus = 502;
    const std::string expectedCode = scenario.expectedCode;
    if (expectedCode == "timeout") {
        expectedStatus = 504;
    } else if (expectedCode == "unavailable") {
        expectedStatus = 503;
    } else if (expectedCode == "invalid_argument") {
        expectedStatus = 400;
    } else if (expectedCode == "internal_error") {
        expectedStatus = 500;
    }
    ASSERT_EQ(response.response->statusCode, expectedStatus) << response.response->body;
    const auto status = Json::parse(response.response->body);
    SCOPED_TRACE(status.dump());
    EXPECT_EQ(status.at("error").at("code"), scenario.expectedCode);
    EXPECT_EQ(status.at("error").at("execution_may_continue"), scenario.mayContinue);
    if (!scenario.stopBeforeExecution && !scenario.executorException) {
        EXPECT_EQ(status.at("error").at("external_code"), 17);
        EXPECT_EQ(status.at("error").at("diagnostics"), "独立诊断");
    }
    EXPECT_FALSE(status.contains("result_size"));
    EXPECT_FALSE(status.contains("status_url"));
    EXPECT_FALSE(status.contains("result_url"));
    EXPECT_FALSE(status.at("job_id").get<std::string>().empty());
    EXPECT_FALSE(status.at("request_id").get<std::string>().empty());
    EXPECT_TRUE(WaitDirectory(scenario.removed ? 404 : 200));
    EXPECT_TRUE(m_master->IsNodeRegistered(m_workerEndpoint));
    EXPECT_EQ(m_plugin.calls.load(), scenario.stopBeforeExecution ? 0 : 1);
}
INSTANTIATE_TEST_SUITE_P(
    ErrorPropagation, ExecutionOutcomeFlowTest,
    ::testing::Values(
        ExecutionFlowScenario{"ExecutionFailed", ExecutionCode::kExecutionFailed, "execution_failed"},
        ExecutionFlowScenario{"Timeout", ExecutionCode::kTimeout, "timeout", false, true},
        ExecutionFlowScenario{"InvalidArgument", ExecutionCode::kInvalidArgument, "invalid_argument"},
        ExecutionFlowScenario{"Unavailable", ExecutionCode::kUnavailable, "unavailable"},
        ExecutionFlowScenario{"Internal", ExecutionCode::kInternal, "internal_error"},
        ExecutionFlowScenario{
            "ExecutorException", ExecutionCode::kInternal, "execution_failed", false, false, false, true
        },
        // 控制根期限先确定业务终态；尚无节点未启动证明时保持保守事实，与最终calls=0独立。
        ExecutionFlowScenario{"UnclaimedTimeout", ExecutionCode::kTimeout, "timeout", false, true, true},
        ExecutionFlowScenario{"InstanceMismatch", ExecutionCode::kInstanceMismatch, "unavailable", true, true},
        ExecutionFlowScenario{
            "CombinedInstanceMismatch", ExecutionCode::kInstanceMismatch, "unavailable", true, true, false, false, true
        },
        ExecutionFlowScenario{
            "CombinedTransportFailure", ExecutionCode::kTransportFailure, "unavailable", true, true, false, false, true
        }
    ),
    [](const ::testing::TestParamInfo<ExecutionFlowScenario>& info) { return info.param.name; }
);
}  // namespace
}  // namespace dcp
