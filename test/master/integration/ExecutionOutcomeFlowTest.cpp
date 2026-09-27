/**
 * @file ExecutionOutcomeFlowTest.cpp
 * @brief Plugin 错误经 Worker、Master 到 HTTP 的全链路合同测试
 */

#include <chrono>
#include <filesystem>
#include <memory>
#include <string>
#include <utility>

#include <brpc/closure_guard.h>
#include <brpc/controller.h>
#include <brpc/server.h>
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include <unistd.h>

#include "Http/HttpGateway.h"
#include "Job/JobRegistry.h"
#include "Job/JobService.h"
#include "Plugin/PluginClient.h"
#include "Plugin/PluginDirectory.h"
#include "Plugin/PluginService.h"
#include "Runtime/RuntimeDb.h"
#include "Task/TaskService.h"
#include "Task/WorkerExecutionV2Rpc.h"
#include "Worker/WorkerClient.h"
#include "Worker/WorkerService.h"
#include "plugin_runtime_v2.pb.h"

namespace dcp {
namespace {

using PluginResponse = dcp::plugin::v2::PluginCalculateResponse;

struct ExecutionFlowScenario
{
    const char* name;
    PluginResponse::ErrorCode pluginErrorCode;
    bool stopPluginBeforeCalculate = false;
    bool pluginMustBeRemoved = false;
    /// 北向 HTTP 状态码：模型计算失败 500、超时 504、可重试失败 503
    int expectedHttpStatus = 503;
    /// 北向统一错误码（HttpGateway 的 ErrorCode 数值）：kUnavailable = 2002、kTimeout = 2003、kExecutionFailed = 2004
    int expectedErrorCode = 2002;
    int rpcErrorCode = 0;
};

class FailingPluginRpc final : public dcp::plugin::v2::PluginRuntimeV2Service
{
public:
    void Probe(google::protobuf::RpcController*, const dcp::plugin::v2::ProbeRequest*,
               dcp::plugin::v2::ProbeResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard doneGuard(done);
        auto* plugin = response->mutable_plugin();
        plugin->set_id(7);
        plugin->set_type(dcp::common::v2::Plugin::MODEL);
        plugin->set_name("全链路测试插件");
        response->set_instance_id("plugin-instance");
    }

    void Calculate(google::protobuf::RpcController* controller, const dcp::plugin::v2::PluginCalculateRequest*,
                   PluginResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard doneGuard(done);
        response->set_success(false);
        response->set_error_code(errorCode);
        response->set_message("注入 Plugin 执行失败");
        if (rpcErrorCode != 0) {
            static_cast<brpc::Controller*>(controller)->SetFailed(rpcErrorCode, "注入 RPC 错误");
        }
    }

    PluginResponse::ErrorCode errorCode = PluginResponse::EXECUTION_FAILED;
    int rpcErrorCode = 0;
};

class ExecutionOutcomeFlowTest : public ::testing::TestWithParam<ExecutionFlowScenario>
{
protected:
    ExecutionOutcomeFlowTest()
        : m_pluginClient(PluginClientOptions{100, 500, std::chrono::milliseconds(100)}),
          m_pluginService(
              {}, m_pluginDirectory,
              [&](worker::PluginTarget target, std::string payload, execution_contract::ExecutionDone done) {
                  m_pluginClient.CalculateAsync(std::move(target), std::move(payload), std::move(done));
              }),
          m_taskService({}, m_pluginService),
          m_workerRpc(&m_taskService, "worker-instance"),
          m_workerClient(WorkerClientOptions{100, 1000})
    {
    }

    void SetUp() override
    {
        m_pluginRpc.errorCode = GetParam().pluginErrorCode;
        m_pluginRpc.rpcErrorCode = GetParam().rpcErrorCode;
        ASSERT_EQ(0, m_pluginServer.AddService(&m_pluginRpc, brpc::SERVER_DOESNT_OWN_SERVICE));
        ASSERT_EQ(0, m_pluginServer.Start("127.0.0.1:0", nullptr));
        m_pluginServerRunning = true;
        m_pluginEndpoint = Endpoint(m_pluginServer);

        worker::RegisterPluginCommand registration;
        registration.identity = {{PluginType::kModel, "", 7}, "全链路测试插件"};
        registration.instanceId = "plugin-instance";
        registration.rpcEndpoint = m_pluginEndpoint;
        ASSERT_TRUE(m_pluginService.ReplaceVerified(registration).IsSuccess());
        ASSERT_TRUE(m_taskService.Start());

        m_workerRpc.SetReady(true);
        ASSERT_EQ(0, m_workerServer.AddService(&m_workerRpc, brpc::SERVER_DOESNT_OWN_SERVICE));
        ASSERT_EQ(0, m_workerServer.Start("127.0.0.1:0", nullptr));
        m_workerServerRunning = true;
        m_workerEndpoint = Endpoint(m_workerServer);

        m_databasePath = std::filesystem::temp_directory_path() /
                         ("dcp_execution_outcome_flow_" + std::to_string(getpid()) + "_" + GetParam().name + ".db");
        std::filesystem::remove(m_databasePath);
        m_runtimeDb = std::make_unique<RuntimeDb>(RuntimeDbOptions{m_databasePath, "master"});
        ASSERT_EQ(RuntimeDbInitResult::kReady, m_runtimeDb->Initialize(getpid()));
        WorkerServiceOptions workerOptions;
        workerOptions.heartbeatTimeout = std::chrono::milliseconds::max();
        m_workerService = std::make_unique<WorkerService>(workerOptions, *m_runtimeDb);
        ASSERT_TRUE(m_workerService->RegisterWorkerV2(m_workerEndpoint, "worker-instance", 1).accepted);
        WorkerPluginReport report;
        report.session = {m_workerEndpoint, "worker-instance"};
        report.plugins.push_back({{PluginType::kModel, "", 7}, "全链路测试插件"});
        ASSERT_TRUE(m_workerService->ApplyPluginReport(report).accepted);

        JobExecutionPort executionPort;
        executionPort.calculate = [this](WorkerDispatchTarget target, execution_contract::ExecutionCommand command,
                                         execution_contract::ExecutionDone done) {
            m_workerClient.CalculateAsync(std::move(target), std::move(command), std::move(done));
        };
        m_jobService = std::make_unique<JobService>(m_jobRegistry, *m_workerService, std::move(executionPort));
        // 必须 Start 开放准入闸门：否则 Calculate 在闸门前就被拒为 kUnavailable，
        // 而 kUnavailable 恰好也映射 503/2002，会使 ExecutionFailed 等场景**假通过**
        ASSERT_TRUE(m_jobService->Start());
        m_gateway = std::make_unique<HttpGateway>(*m_workerService, *m_jobService);
    }

    void TearDown() override
    {
        m_gateway.reset();
        m_jobService.reset();
        if (m_workerServerRunning) {
            m_workerServer.Stop(0);
            m_workerServer.Join();
            m_workerServerRunning = false;
        }
        m_taskService.Stop();
        if (m_pluginServerRunning) {
            m_pluginServer.Stop(0);
            m_pluginServer.Join();
            m_pluginServerRunning = false;
        }
        m_workerService.reset();
        m_runtimeDb.reset();
        std::filesystem::remove(m_databasePath);
    }

    static std::string Endpoint(const brpc::Server& server)
    {
        return "127.0.0.1:" + std::to_string(server.listen_address().port);
    }

    void StopPluginServer()
    {
        m_pluginServer.Stop(0);
        m_pluginServer.Join();
        m_pluginServerRunning = false;
    }

    FailingPluginRpc m_pluginRpc;
    brpc::Server m_pluginServer;
    bool m_pluginServerRunning = false;
    std::string m_pluginEndpoint;
    PluginDirectory m_pluginDirectory;
    PluginClient m_pluginClient;
    PluginService m_pluginService;
    TaskService m_taskService;
    WorkerExecutionV2Rpc m_workerRpc;
    brpc::Server m_workerServer;
    bool m_workerServerRunning = false;
    std::string m_workerEndpoint;
    WorkerClient m_workerClient;
    std::filesystem::path m_databasePath;
    std::unique_ptr<RuntimeDb> m_runtimeDb;
    std::unique_ptr<WorkerService> m_workerService;
    JobRegistry m_jobRegistry;
    std::unique_ptr<JobService> m_jobService;
    std::unique_ptr<HttpGateway> m_gateway;
};

TEST_P(ExecutionOutcomeFlowTest, PluginFailureMapsToHttpContractAndAppliesRemovalPolicy)
{
    if (GetParam().stopPluginBeforeCalculate) {
        StopPluginServer();
    }

    GatewayHttpRequest request;
    request.method = "POST";
    request.path = "/api/dcp/v1/plugins/model/7/calculate";
    request.body = "{}";
    const GatewayHttpResponse response = m_gateway->Handle(request);

    EXPECT_EQ(GetParam().expectedHttpStatus, response.status);
    const auto responseJson = nlohmann::json::parse(response.body);
    EXPECT_EQ(GetParam().expectedErrorCode, responseJson.at("code"));
    EXPECT_EQ(GetParam().pluginMustBeRemoved ? 0U : 1U, m_pluginDirectory.Count());
    EXPECT_TRUE(m_workerService->HasWorker(m_workerEndpoint));
}

INSTANTIATE_TEST_SUITE_P(
    ErrorPropagation, ExecutionOutcomeFlowTest,
    ::testing::Values(
        ExecutionFlowScenario{"ExecutionFailed", PluginResponse::EXECUTION_FAILED, false, false, 500, 2004},
        // 模型计算失败为确定性失败（重试无效），单独映射 500 / kExecutionFailed(2004)，
        // 不再与可重试的 503 / kUnavailable(2002) 混用
        // 超时与“容量满/不可用”语义不同：前者执行是否完成未知且不得透明重试，
        // 故单独映射 504 / kTimeout(2003)，不再压到 503 / kUnavailable(2002)
        ExecutionFlowScenario{"Timeout", PluginResponse::TIMEOUT, false, false, 504, 2003},
        ExecutionFlowScenario{"RpcFailure", PluginResponse::EXECUTION_FAILED, false, false, 503, 2002, brpc::EINTERNAL},
        ExecutionFlowScenario{"TransportFailure", PluginResponse::EXECUTION_FAILED, true, true},
        ExecutionFlowScenario{"InstanceMismatch", PluginResponse::INSTANCE_MISMATCH, false, true}),
    [](const ::testing::TestParamInfo<ExecutionFlowScenario>& info) { return info.param.name; });

}  // namespace
}  // namespace dcp
