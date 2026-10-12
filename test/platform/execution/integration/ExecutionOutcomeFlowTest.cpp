#include "support/PluginCapabilitiesTestSupport.h"
/** @brief Plugin 错误经正式 Worker、Master Job 到 HTTP 状态的纵向合同。 */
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
#include <httplib.h>
#include <nlohmann/json.hpp>

#include "application/PlatformApp.h"
#include "contracts/PluginContract.h"
#include "infra/identity/Uuid.h"
#include "plugin_runtime_v8.pb.h"
#include "plugins/framework/execution/PluginTaskRpcBinding.h"
#include "plugins/framework/registration/PluginRegistrationClient.h"
#include "support/JobTestSupport.h"
#include "support/PluginAdvertisementTestSupport.h"
#include "support/PortUtils.h"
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
    bool rpcFailure = false;
};
class FailingPluginRpc final : public plugin::v8::PluginRuntimeService
{
public:
    void Probe(
        google::protobuf::RpcController*, const plugin::v8::ProbeRequest*, plugin::v8::ProbeResponse* response,
        google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        response->set_protocol_version(8);
        protocol::v8::WriteAdvertisement(dcp::test::AdvertisePublication(descriptor), response->mutable_plugin());
        response->set_instance_id(instanceId);
        response->set_instance_name("failure-test");
    }
    void Execute(
        google::protobuf::RpcController* controller, const execution::v8::ExecuteRequest* request,
        execution::v8::ExecuteResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        ++calls;
        if (scenario.rpcFailure) {
            static_cast<brpc::Controller*>(controller)->SetFailed(brpc::EINTERNAL, "注入 RPC 错误");
            return;
        }
        std::string error;
        const auto invocation = protocol::v8::ReadInvocation(*request, 1024, error);
        if (!invocation) {
            static_cast<brpc::Controller*>(controller)->SetFailed("测试执行封装无效");
            return;
        }
        protocol::v8::WriteOutcome(
            request->request_id(), execution_contract::MakePluginSelection(*invocation),
            descriptor.operations.front().output, instanceId,
            execution_contract::ExecutionOutcome::Failed(
                scenario.pluginCode, "注入算法错误", "独立诊断", 17, scenario.mayContinue
            ),
            response
        );
    }
    void ExecuteStream(
        google::protobuf::RpcController* raw, const task_stream::v8::TaskStreamOpenRequest* request,
        task_stream::v8::TaskStreamOpenResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        if (scenario.rpcFailure) {
            ++calls;
            static_cast<brpc::Controller*>(raw)->SetFailed(brpc::EINTERNAL, "注入 RPC 错误");
            return;
        }
        std::string error;
        const auto metadata = protocol::v8::ReadStreamAuthorization(request->invocation(), 1024, error);
        if (!metadata) {
            raw->SetFailed("测试流封装无效");
            return;
        }
        TaskStreamContext context;
        context.requestId = metadata->requestId;
        context.selection = metadata->selection;
        context.outputSchema = descriptor.operations.front().output;
        context.pluginInstanceId = instanceId;
        context.inputBytes = metadata->inputBytes;
        context.maxInputBytes = 1024;
        context.maxResultBytes = metadata->maxResultBytes;
        context.deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(metadata->remainingTimeoutMs);
        const auto session = streams->Accept(
            *static_cast<brpc::Controller*>(raw), std::move(context),
            [this](TaskRequest, TaskDone finished) {
                ++calls;
                auto result = TaskOutcome::Failed(
                    scenario.pluginCode, "注入算法错误",
                    scenario.mayContinue ? execution_contract::ExecutionFact::kMayContinue
                                         : execution_contract::ExecutionFact::kUnspecified
                );
                auto& failure = std::get<execution_contract::ExecutionFailure>(result.value);
                failure.diagnostics = "独立诊断";
                failure.externalCode = 17;
                finished(std::move(result));
            }
        );
        response->set_protocol_version(8);
        response->set_accepted(bool(session));
    }
    std::unique_ptr<TaskStream> streams;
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
        master.role = PlatformRole::kControl;
        master.httpPort = test::AllocateAvailablePort();
        master.rpcEndpoint = "127.0.0.1:" + std::to_string(test::AllocateAvailablePort());
        master.projection.dbPath = m_directory / "runtime.db";
        master.results.directory = m_directory / "results";
        master.results.minFreeBytes = 0;
        master.jobs.resultRetention = 1s;
        m_master = std::make_unique<PlatformApp>(master);
        ASSERT_TRUE(m_master->Start());
        PlatformOptions worker;
        worker.role = PlatformRole::kExecution;
        worker.controlEndpoint = master.rpcEndpoint;
        worker.rpcEndpoint = "127.0.0.1:" + std::to_string(test::AllocateAvailablePort());
        worker.registration.heartbeatInterval = 50ms;
        m_workerEndpoint = worker.rpcEndpoint;
        m_worker = std::make_unique<PlatformApp>(worker);
        ASSERT_TRUE(m_worker->Start());
        m_client = std::make_unique<httplib::Client>("127.0.0.1", master.httpPort);
        m_client->set_read_timeout(3, 0);
        m_plugin.scenario = GetParam();
        payload::FileStoreOptions storage;
        storage.directory = m_directory / "plugin";
        storage.minFreeBytes = 0;
        m_plugin.streams =
            std::make_unique<TaskStream>(TaskStreamOptions{std::make_shared<payload::FileStore>(storage)});
        ASSERT_EQ(m_pluginServer.AddService(&m_plugin, brpc::SERVER_DOESNT_OWN_SERVICE), 0);
        ASSERT_EQ(m_pluginServer.Start("127.0.0.1:0", nullptr), 0);
        const auto endpoint = "127.0.0.1:" + std::to_string(m_pluginServer.listen_address().port);
        PluginRegistrationClient registration({worker.rpcEndpoint, 1000});
        const auto registered = registration.RegisterPlugin(
            test::Definition(m_plugin.descriptor), endpoint, m_plugin.instanceId, "failure-test",
            dcp::test::EnabledCapabilities(m_plugin.descriptor)
        );
        ASSERT_TRUE(registered.accepted) << registered.message;
        ASSERT_TRUE(WaitDirectory(200));
    }
    void TearDown() override
    {
        if (m_master) {
            m_master->Close();
        }
        m_plugin.streams->Close();
        EXPECT_TRUE(m_plugin.streams->WaitDrained(1s));
        m_pluginServer.Stop(0);
        m_pluginServer.Join();
        if (m_worker) {
            // 模拟服务只有同步Execute，Join后没有执行或通知借用；准确报告这个事实。
            // 生产端不能从逻辑失败或失联推导退出。
            TaskInvocationClient lifecycle(m_workerEndpoint, plugin::BindPluginTaskRpc(), m_plugin.instanceId);
            for (auto state : m_worker->ExecutionStates()) {
                state.phase = execution_contract::ExecutionPhase::kDrained;
                EXPECT_TRUE(lifecycle.Report(state, m_worker->InstanceId()));
            }
            EXPECT_TRUE(m_worker->Stop());
        }
        if (m_master) {
            m_master->Stop();
        }
        m_client.reset();
        m_worker.reset();
        m_master.reset();
        m_plugin.streams.reset();
        std::filesystem::remove_all(m_directory);
    }
    bool WaitDirectory(int expected)
    {
        const auto limit = std::chrono::steady_clock::now() + 3s;
        while (std::chrono::steady_clock::now() < limit) {
            const auto response = m_client->Get("/api/dcp/v3/plugins/test.binary");
            if (response && response->status == expected) {
                return true;
            }
            std::this_thread::sleep_for(2ms);
        }
        return false;
    }
    Json WaitTerminal(const std::string& url)
    {
        const auto limit = std::chrono::steady_clock::now() + 3s;
        while (std::chrono::steady_clock::now() < limit) {
            const auto response = m_client->Get(url);
            if (response && response->status == 200) {
                const auto status = Json::parse(response->body);
                if (status.at("state") == "failed" || status.at("state") == "timed_out") {
                    return status;
                }
            }
            std::this_thread::sleep_for(2ms);
        }
        throw std::runtime_error("失败 Job 未收敛");
    }
    std::filesystem::path m_directory;
    std::string m_workerEndpoint;
    FailingPluginRpc m_plugin;
    brpc::Server m_pluginServer;
    std::unique_ptr<PlatformApp> m_master;
    std::unique_ptr<PlatformApp> m_worker;
    std::unique_ptr<httplib::Client> m_client;
};
TEST_P(ExecutionOutcomeFlowTest, FailureStatePreservesFactsAndOnlyInvalidatesFailedPluginInstance)
{
    const auto& scenario = GetParam();
    if (scenario.stopBeforeExecution) {
        m_pluginServer.Stop(0);
        m_pluginServer.Join();
    }
    const httplib::Headers headers{{"DCP-Plugin-Version", "1.0"},     {"DCP-Package-Digest", std::string(64, 'a')},
                                   {"DCP-Operation", "binary.copy"},  {"DCP-Input-Schema", "binary.input"},
                                   {"DCP-Input-Schema-Version", "1"}, {"DCP-Request-Id", "failure-request"},
                                   {"DCP-Timeout-Ms", "2000"},        {"DCP-Max-Result-Bytes", "1024"}};
    const auto response =
        m_client->Post("/api/dcp/v3/plugins/test.binary/jobs", headers, "input", "application/x-protobuf");
    ASSERT_TRUE(response);
    ASSERT_EQ(response->status, 202) << response->body;
    const auto admitted = Json::parse(response->body);
    const auto status = WaitTerminal(admitted.at("status_url").get<std::string>());
    SCOPED_TRACE(status.dump());
    EXPECT_EQ(status.at("error").at("code"), scenario.expectedCode);
    EXPECT_EQ(status.at("error").at("execution_may_continue"), scenario.mayContinue);
    if (!scenario.stopBeforeExecution && !scenario.rpcFailure) {
        EXPECT_EQ(status.at("error").at("external_code"), 17);
        EXPECT_EQ(status.at("error").at("diagnostics"), "独立诊断");
    }
    EXPECT_FALSE(status.contains("result_bytes"));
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
        ExecutionFlowScenario{"RpcFailure", ExecutionCode::kInternal, "internal_error", false, true, false, true},
        ExecutionFlowScenario{"TransportFailure", ExecutionCode::kInternal, "unavailable", true, true, true},
        ExecutionFlowScenario{"InstanceMismatch", ExecutionCode::kInstanceMismatch, "unavailable", true, true}
    ),
    [](const ::testing::TestParamInfo<ExecutionFlowScenario>& info) { return info.param.name; }
);
}  // namespace
}  // namespace dcp
