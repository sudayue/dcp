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
#include <gtest/gtest-spi.h>
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "HttpClient.h"
#include "application/PlatformApp.h"
#include "contracts/PluginRegistration.h"
#include "infra/identity/Uuid.h"
#include "plugins/framework/AbiTestFixture.h"
#include "plugins/framework/delivery/PluginRuntimeRpc.h"
#include "plugins/framework/delivery/PluginTaskDelivery.h"
#include "plugins/framework/delivery/PluginTaskRpcBinding.h"
#include "plugins/framework/execution/PluginRuntime.h"
#include "plugins/framework/registration/PluginRegistrationClient.h"
#include "support/JobTestSupport.h"
#include "support/PluginAdvertisementTestSupport.h"
#include "support/PluginRegistrationTestSupport.h"
#include "support/PortUtils.h"
#include "support/ScopeExit.h"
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
    int expectedCode;
    bool removed = false;
    bool rejectBeforeExecution = false;
    bool executorException = false;
    bool combined = false;
};
bool FailsAtClaim(ExecutionCode code)
{
    return code == ExecutionCode::kInstanceMismatch || code == ExecutionCode::kTransportFailure;
}

std::shared_ptr<plugin::AbiPlugin> MakeFailingAlgorithm(
    PluginAdvertisement publication, ExecutionFlowScenario scenario, std::atomic<int>& calls
)
{
    return plugin::test_fixture::MakeAbiPlugin(
        std::move(publication),
        [scenario, &calls](const dcp_plugin_call& call, dcp_plugin_buffer&) -> int32_t {
            ++calls;
            if (scenario.executorException) {
                throw std::runtime_error("注入执行器异常");
            }
            call.emit(call.user, DCP_PLUGIN_MESSAGE, plugin::Borrow("注入算法错误"));
            call.emit(call.user, DCP_PLUGIN_DIAGNOSTICS, plugin::Borrow("独立诊断"));
            call.set_external_code(call.user, 17);
            switch (scenario.pluginCode) {
                case ExecutionCode::kTimeout:
                    while (call.should_stop(call.user) == 0) {
                        std::this_thread::sleep_for(1ms);
                    }
                    return DCP_PLUGIN_STOPPED;
                case ExecutionCode::kInvalidArgument:
                    return DCP_PLUGIN_INVALID_INPUT;
                case ExecutionCode::kUnavailable:
                    return DCP_PLUGIN_UNAVAILABLE;
                case ExecutionCode::kExecutionFailed:
                    return DCP_PLUGIN_FAILED;
                case ExecutionCode::kInternal:
                    return DCP_PLUGIN_INTERNAL;
                default:
                    ADD_FAILURE() << "领取失败的请求不应进入插件";
                    return DCP_PLUGIN_INTERNAL;
            }
        }
    );
}

struct FailingPlugin
{
    std::shared_ptr<TaskStream> streams;
    std::shared_ptr<TaskInvocationClient> lifecycle;
    std::shared_ptr<plugin::PluginShutdown> shutdown = std::make_shared<plugin::PluginShutdown>();
    std::unique_ptr<plugin::PluginRuntime> runtime;
    std::unique_ptr<plugin::PluginRuntimeRpc> rpc;
    std::unique_ptr<plugin::PluginTaskDelivery> delivery;
    PluginAdvertisement advertisement = test::MakeJobDescriptor();
    std::string instanceId = GenerateUuidV4();
    std::atomic<int> calls{0};
};
class ExecutionOutcomeFlowTest : public ::testing::TestWithParam<ExecutionFlowScenario>
{
protected:
    enum class SetupStage
    {
        kMaster,
        kWorker,
        kStreams,
        kRuntime,
        kDelivery,
        kRpc,
        kRegistration,
    };
    std::optional<SetupStage> m_failSetupAfter;
    void SetUp() override { SetUpScenario(GetParam()); }
    void SetUpScenario(const ExecutionFlowScenario& scenario)
    {
        m_directory = std::filesystem::temp_directory_path() / ("dcp-outcome-flow-" + GenerateUuidV4());
        PlatformOptions master;

        master.role = scenario.combined ? PlatformRole::kCombined : PlatformRole::kControl;
        master.httpPort = test::AllocateAvailablePort();
        master.rpcEndpoint = "127.0.0.1:" + std::to_string(test::AllocateAvailablePort());
        master.projection.dbPath = m_directory / "runtime.db";
        master.invocationTimeout = 2s;
        master.payloadDirectory = m_directory / "master-payload";
        master.resultCacheDirectory = m_directory / "master-results";
        m_master = std::make_unique<PlatformApp>(master);
        ASSERT_TRUE(m_master->Start());
        ASSERT_FALSE(m_failSetupAfter == SetupStage::kMaster) << "故意中断夹具装配";
        PlatformOptions worker;

        worker.role = PlatformRole::kExecution;
        worker.controlEndpoint = master.rpcEndpoint;
        worker.rpcEndpoint =
            scenario.combined ? master.rpcEndpoint : "127.0.0.1:" + std::to_string(test::AllocateAvailablePort());
        worker.registration.heartbeatInterval = 50ms;
        worker.payloadDirectory = m_directory / "worker-payload";
        worker.projection.dbPath = m_directory / "worker-runtime.db";
        m_workerEndpoint = worker.rpcEndpoint;
        if (!scenario.combined) {
            m_worker = std::make_unique<PlatformApp>(worker);
            ASSERT_TRUE(m_worker->Start());
        }
        ASSERT_FALSE(m_failSetupAfter == SetupStage::kWorker) << "故意中断夹具装配";
        m_client = std::make_unique<dcp::test::HttpClient>("127.0.0.1", master.httpPort);
        storage::FileStoreOptions storage;
        storage.directory = m_directory / "plugin";
        storage.minFreeSize = 0;
        auto files = std::make_shared<storage::FileStore>(storage);
        m_plugin.streams = std::make_shared<TaskStream>(TaskStreamOptions{files});
        ASSERT_FALSE(m_failSetupAfter == SetupStage::kStreams) << "故意中断夹具装配";
        m_plugin.lifecycle = std::make_shared<TaskInvocationClient>(
            worker.rpcEndpoint, plugin::BindPluginTaskRpc(), m_plugin.instanceId
        );
        const auto policy = test::EnableAllOperations(m_plugin.advertisement);
        plugin::PluginRuntimeOptions runtime;
        runtime.configuration.instanceId = m_plugin.instanceId;
        runtime.configuration.instanceName = "failure-test";
        auto& execution = runtime.configuration.execution;
        execution.author.operations = policy.enabledOperations;
        execution.author.maxActiveExecutions = policy.maxActiveExecutions;
        execution.maxLiveSessions = policy.maxLiveSessions;
        execution.maxQueuedTasks = policy.publishedLimits.maxQueuedTasks;
        execution.maxQueuedInputBytes = policy.publishedLimits.maxQueuedInputBytes;
        execution.maxRetainedInputBytes = scenario.rejectBeforeExecution ? 1 : 1024 * 1024;
        execution.maxCallInputBytes = execution.maxRetainedInputBytes;
        execution.executionTimeout = 0ms;
        execution.shutdownTimeout = 1s;
        runtime.reportExit = [client = m_plugin.lifecycle](auto state, const auto& node) {
            return client->Report(state, node);
        };
        runtime.shutdown = m_plugin.shutdown;
        runtime.files = files;
        runtime.authorize = [scenario, client = m_plugin.lifecycle](
                                const auto& metadata, auto& deadline
                            ) -> std::optional<execution_contract::ExecutionOutcome> {
            // 传输和实例故障从本机领取边界返回，插件尚未获得执行权。
            if (FailsAtClaim(scenario.pluginCode)) {
                return execution_contract::ExecutionOutcome::Rejected(scenario.pluginCode, "注入领取失败");
            }
            auto failure = client->ClaimExecution(metadata, deadline);
            if (!failure && scenario.pluginCode == ExecutionCode::kTimeout) {
                deadline = std::min(deadline, std::chrono::steady_clock::now() + 50ms);
            }
            return failure;
        };
        m_plugin.runtime = std::make_unique<plugin::PluginRuntime>(
            MakeFailingAlgorithm(m_plugin.advertisement, scenario, m_plugin.calls), std::move(runtime)
        );
        ASSERT_FALSE(m_failSetupAfter == SetupStage::kRuntime) << "故意中断夹具装配";
        plugin::PluginTaskDeliveryOptions delivery;
        delivery.platformEndpoint = worker.rpcEndpoint;
        delivery.instanceId = m_plugin.instanceId;
        delivery.maxLiveSessions = policy.maxLiveSessions;
        delivery.retryBackoff = 2ms;
        delivery.rpcTimeout = 500ms;
        delivery.shutdown = m_plugin.shutdown;
        m_plugin.delivery =
            std::make_unique<plugin::PluginTaskDelivery>(*m_plugin.runtime, m_plugin.streams, std::move(delivery));
        ASSERT_TRUE(m_plugin.delivery->Start());
        ASSERT_FALSE(m_failSetupAfter == SetupStage::kDelivery) << "故意中断夹具装配";
        m_plugin.rpc = std::make_unique<plugin::PluginRuntimeRpc>(*m_plugin.runtime, m_plugin.delivery.get());
        ASSERT_TRUE(m_plugin.rpc->RegisterServices(m_pluginServer));
        ASSERT_EQ(m_pluginServer.Start("127.0.0.1:0", nullptr), 0);
        ASSERT_FALSE(m_failSetupAfter == SetupStage::kRpc) << "故意中断夹具装配";
        const auto endpoint = "127.0.0.1:" + std::to_string(m_pluginServer.listen_address().port);
        const PluginRegistrationClientOptions registration{worker.rpcEndpoint, 1000};
        const auto registered = PreparePluginRegistration(
                                    registration, {m_plugin.instanceId, endpoint, "failure-test",
                                                   dcp::test::EnableAllOperations(m_plugin.advertisement)}
        )
                                    .registerPlugin();
        ASSERT_TRUE(registered.accepted) << registered.message;
        ASSERT_TRUE(WaitDirectory(200));
        ASSERT_FALSE(m_failSetupAfter == SetupStage::kRegistration) << "故意中断夹具装配";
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
        if (m_plugin.delivery) {
            m_plugin.delivery->CloseAdmission();
        }
        if (m_plugin.runtime) {
            m_plugin.runtime->RequestStop();
        }
        if (m_plugin.streams) {
            m_plugin.streams->Close();
            test::RequireTestDrain(m_plugin.streams->WaitDrained(remaining()), "结果流程插件流");
        }
        if (m_plugin.runtime) {
            test::RequireTestDrain(m_plugin.runtime->WaitStopped(), "结果流程插件运行时");
        }
        if (m_plugin.delivery) {
            test::RequireTestDrain(m_plugin.delivery->WaitDrained(remaining()), "结果流程结果确认");
        }
        m_pluginServer.Stop(0);
        m_pluginServer.Join();
        if (m_worker) {
            test::RequireTestDrain(m_worker->Stop(), "结果流程执行节点");
        }
        if (m_master) {
            test::RequireTestDrain(m_master->Stop(), "结果流程控制节点");
        }
        m_client.reset();
        m_worker.reset();
        m_master.reset();
        m_plugin.rpc.reset();
        m_plugin.delivery.reset();
        m_plugin.runtime.reset();
        m_plugin.lifecycle.reset();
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
class PartialExecutionOutcomeFlowFixture final : public ExecutionOutcomeFlowTest
{
public:
    using Stage = SetupStage;
    void Prepare(Stage stage)
    {
        m_failSetupAfter = stage;
        SetUpScenario({"PartialSetup", ExecutionCode::kExecutionFailed, 301});
    }
    void Cleanup() { TearDown(); }
    bool IsClean() const
    {
        return !m_master && !m_worker && !m_plugin.runtime && !m_plugin.delivery && !m_plugin.streams &&
               !std::filesystem::exists(m_directory);
    }

private:
    void TestBody() override {}
};
TEST(ExecutionOutcomeFlowSetupTest, EveryConstructedPrefixCanFailAndReleaseItsRealResources)
{
    using Stage = PartialExecutionOutcomeFlowFixture::Stage;
    for (const auto stage :
         {Stage::kMaster, Stage::kWorker, Stage::kStreams, Stage::kRuntime, Stage::kDelivery, Stage::kRpc,
          Stage::kRegistration}) {
        SCOPED_TRACE(static_cast<int>(stage));
        PartialExecutionOutcomeFlowFixture fixture;
        test::ScopeExit cleanup([&] { fixture.Cleanup(); });
        ::testing::TestPartResultArray failures;
        {
            ::testing::ScopedFakeTestPartResultReporter reporter(
                ::testing::ScopedFakeTestPartResultReporter::INTERCEPT_ONLY_CURRENT_THREAD, &failures
            );
            fixture.Prepare(stage);
        }
        ASSERT_EQ(failures.size(), 1);
        EXPECT_TRUE(failures.GetTestPartResult(0).fatally_failed());
        EXPECT_NE(std::string(failures.GetTestPartResult(0).message()).find("故意中断夹具装配"), std::string::npos);
        cleanup.Run();
        EXPECT_TRUE(fixture.IsClean());
    }
}

TEST_P(ExecutionOutcomeFlowTest, FailureStatePreservesFactsAndOnlyInvalidatesFailedPluginInstance)
{
    const auto& scenario = GetParam();
    const auto response = m_client->Request(
        brpc::HTTP_METHOD_POST, "/api/dcp/v4/plugins/test.binary/calculate", "input", "application/x-protobuf"
    );
    if (!response.response) {
        FAIL() << "故障场景请求未收到HTTP响应：" << response.transportError;
    }
    int expectedStatus = 500;
    const auto expectedCode = scenario.expectedCode;
    if (expectedCode == 402) {
        expectedStatus = 504;
    } else if (expectedCode == 201) {
        expectedStatus = 503;
    } else if (expectedCode == 101) {
        expectedStatus = 400;
    } else if (expectedCode == 501) {
        expectedStatus = 500;
    }
    ASSERT_EQ(response.response->statusCode, expectedStatus) << response.response->body;
    const auto status = Json::parse(response.response->body);
    SCOPED_TRACE(status.dump());
    EXPECT_EQ(status.at("error_code"), scenario.expectedCode);
    EXPECT_TRUE(status.at("error_message").is_string());
    EXPECT_EQ(status.size(), 2U);
    EXPECT_TRUE(WaitDirectory(scenario.removed ? 404 : 200));
    EXPECT_TRUE(m_master->IsNodeRegistered(m_workerEndpoint));
    EXPECT_EQ(m_plugin.calls.load(), (scenario.rejectBeforeExecution || FailsAtClaim(scenario.pluginCode)) ? 0 : 1);
}
INSTANTIATE_TEST_SUITE_P(
    ErrorPropagation, ExecutionOutcomeFlowTest,
    ::testing::Values(
        ExecutionFlowScenario{"ExecutionFailed", ExecutionCode::kExecutionFailed, 301},
        ExecutionFlowScenario{"Timeout", ExecutionCode::kTimeout, 402},
        ExecutionFlowScenario{"InvalidArgument", ExecutionCode::kInvalidArgument, 101},
        ExecutionFlowScenario{"Unavailable", ExecutionCode::kUnavailable, 201},
        ExecutionFlowScenario{"Internal", ExecutionCode::kInternal, 501},
        ExecutionFlowScenario{"ExecutorException", ExecutionCode::kInternal, 301, false, false, true},
        ExecutionFlowScenario{"DirectDeliveryUnavailable", ExecutionCode::kUnavailable, 201, false, true},
        ExecutionFlowScenario{"InstanceMismatch", ExecutionCode::kInstanceMismatch, 201, true},
        ExecutionFlowScenario{
            "CombinedInstanceMismatch", ExecutionCode::kInstanceMismatch, 201, true, false, false, true
        },
        ExecutionFlowScenario{
            "CombinedTransportFailure", ExecutionCode::kTransportFailure, 201, true, false, false, true
        }
    ),
    [](const ::testing::TestParamInfo<ExecutionFlowScenario>& info) { return info.param.name; }
);
}  // namespace
}  // namespace dcp
