/**
 * @file PluginClientTest.cpp
 * @brief PluginClient 显式实例调用测试
 */

#include <string>
#include <thread>
#include <vector>

#include <brpc/closure_guard.h>
#include <brpc/server.h>
#include <gtest/gtest.h>

#include "Plugin/PluginClient.h"
#include "plugin_runtime.pb.h"
#include "plugin_runtime_v2.pb.h"

namespace dcp {
namespace {

class RecordingPluginService final : public dcp::plugin::v1::PluginRuntimeService
{
public:
    void Handshake(google::protobuf::RpcController*, const dcp::plugin::v1::PluginHandshakeRequest* request,
                   dcp::plugin::v1::PluginHandshakeResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard guard(done);
        handshakeRequest.CopyFrom(*request);
        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_OK);
        response->set_protocol_version(request->protocol_version());
        response->set_instance_id(request->expected_instance_id());
        response->set_contract_digest(request->expected_contract_digest());
    }

    void CalculateExecution(google::protobuf::RpcController*, const dcp::plugin::v1::CalculateExecutionRequest* request,
                            dcp::plugin::v1::CalculateExecutionResponse* response,
                            google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard guard(done);
        calculateRequest.CopyFrom(*request);
        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_OK);
    }

    void StartExecution(google::protobuf::RpcController*, const dcp::plugin::v1::StartExecutionRequest* request,
                        dcp::plugin::v1::StartExecutionResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard guard(done);
        startRequest.CopyFrom(*request);
        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_OK);
    }

    void GetExecution(google::protobuf::RpcController*, const dcp::plugin::v1::GetExecutionRequest* request,
                      dcp::plugin::v1::GetExecutionResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard guard(done);
        getRequest.CopyFrom(*request);
        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_OK);
        response->mutable_status()->set_message(queryErrorMessage);
        response->set_job_id(request->job_id());
        response->set_state(queryState);
        response->set_progress_percent(50);
    }

    void HealthCheck(google::protobuf::RpcController*, const dcp::plugin::v1::PluginHealthCheckRequest*,
                     dcp::plugin::v1::PluginHealthCheckResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard guard(done);
        ++healthCheckCount;
        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_OK);
    }

    dcp::plugin::v1::PluginHandshakeRequest handshakeRequest;
    dcp::plugin::v1::CalculateExecutionRequest calculateRequest;
    dcp::plugin::v1::StartExecutionRequest startRequest;
    dcp::plugin::v1::GetExecutionRequest getRequest;
    dcp::plugin::v1::ExecutionState queryState = dcp::plugin::v1::EXECUTION_STATE_RUNNING;
    std::string queryErrorMessage;
    int healthCheckCount = 0;
};

class RecordingPluginV2Service final : public dcp::plugin::v2::PluginRuntimeV2Service
{
public:
    void Probe(google::protobuf::RpcController*, const dcp::plugin::v2::ProbeRequest*, dcp::plugin::v2::ProbeResponse*,
               google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard guard(done);
    }

    void Calculate(google::protobuf::RpcController*, const dcp::plugin::v2::PluginCalculateRequest* request,
                   dcp::plugin::v2::PluginCalculateResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard guard(done);
        calculateData = request->data();
        response->set_success(calculateSucceeded);
        response->set_data(calculateResult);
        response->set_message(calculateMessage);
    }

    std::string calculateData;
    bool calculateSucceeded = true;
    std::string calculateResult = R"({"output":2})";
    std::string calculateMessage;
};

class PluginClientTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        ASSERT_EQ(0, m_server.AddService(&m_service, brpc::SERVER_DOESNT_OWN_SERVICE));
        ASSERT_EQ(0, m_server.AddService(&m_v2Service, brpc::SERVER_DOESNT_OWN_SERVICE));
        ASSERT_EQ(0, m_server.Start("127.0.0.1:0", nullptr));
        m_endpoint = "127.0.0.1:" + std::to_string(m_server.listen_address().port);
        m_target = {"instance-a", m_endpoint};
    }

    void TearDown() override
    {
        m_server.Stop(0);
        m_server.Join();
    }

    RecordingPluginService m_service;
    RecordingPluginV2Service m_v2Service;
    brpc::Server m_server;
    std::string m_endpoint;
    worker::PluginTarget m_target;
};

TEST_F(PluginClientTest, HandshakeSucceeds)
{
    PluginClient client;
    worker::RegisterPluginCommand command;
    command.instanceId = "instance-a";
    command.rpcEndpoint = m_endpoint;
    command.protocolVersion = 3;
    command.descriptor.contractDigest = "digest-a";

    const HandshakeResult result = client.Handshake(command);
    EXPECT_TRUE(result.succeeded);
    EXPECT_EQ("instance-a", m_service.handshakeRequest.expected_instance_id());
    EXPECT_EQ("digest-a", m_service.handshakeRequest.expected_contract_digest());
}

TEST_F(PluginClientTest, CalculateSucceeds)
{
    PluginClient client;
    const PluginCalculationResult result = client.Calculate(m_target, R"({"input":1})");

    EXPECT_EQ(PluginRpcStatus::kSucceeded, result.status);
    EXPECT_EQ(R"({"input":1})", m_v2Service.calculateData);
    EXPECT_EQ(R"({"output":2})", result.resultJson);
}

TEST_F(PluginClientTest, CalculatePreservesPluginRejection)
{
    m_v2Service.calculateSucceeded = false;
    m_v2Service.calculateResult.clear();
    m_v2Service.calculateMessage = "插件拒绝执行";
    PluginClient client;

    const PluginCalculationResult result = client.Calculate(m_target, R"({"input":1})");

    EXPECT_EQ(PluginRpcStatus::kRejected, result.status);
    EXPECT_EQ("插件拒绝执行", result.errorMessage);
}

TEST_F(PluginClientTest, StartSucceeds)
{
    PluginClient client;
    const PluginStartResult result = client.Start(m_target, "job-1", R"({"input":2})");

    EXPECT_TRUE(result.rpcSucceeded);
    EXPECT_TRUE(result.accepted);
    EXPECT_EQ("job-1", m_service.startRequest.job_id());
    EXPECT_EQ("instance-a", m_service.startRequest.instance_id());
}

TEST_F(PluginClientTest, QuerySucceeds)
{
    PluginClient client;
    const PluginQueryResult result = client.Query(m_target, "job-1");

    EXPECT_TRUE(result.rpcSucceeded);
    EXPECT_TRUE(result.found);
    EXPECT_EQ("job-1", result.jobId);
    EXPECT_EQ(50U, result.progressPercent);
    EXPECT_EQ("job-1", m_service.getRequest.job_id());
    EXPECT_EQ("instance-a", m_service.getRequest.instance_id());
}

TEST_F(PluginClientTest, QueryPreservesFailedExecutionError)
{
    m_service.queryState = dcp::plugin::v1::EXECUTION_STATE_FAILED;
    m_service.queryErrorMessage = "插件原始失败原因";
    PluginClient client;

    const PluginQueryResult result = client.Query(m_target, "failed-job");

    EXPECT_TRUE(result.rpcSucceeded);
    EXPECT_TRUE(result.found);
    EXPECT_EQ(static_cast<int>(dcp::plugin::v1::EXECUTION_STATE_FAILED), result.state);
    EXPECT_EQ("插件原始失败原因", result.errorMessage);
}

TEST_F(PluginClientTest, HealthyReturnsTrue)
{
    PluginClient client;
    worker::RuntimeToken token{m_endpoint, "instance-a"};

    EXPECT_TRUE(client.Healthy(token));
    EXPECT_EQ(1, m_service.healthCheckCount);
}

TEST_F(PluginClientTest, RemoveChannelRequiresExactEndpoint)
{
    PluginClient client;
    ASSERT_EQ(PluginRpcStatus::kSucceeded, client.Calculate(m_target, R"({"input":1})").status);

    const std::string partial = m_endpoint.substr(0, m_endpoint.size() - 1);
    EXPECT_FALSE(client.RemoveChannel(partial));
    EXPECT_TRUE(client.RemoveChannel(m_endpoint));
    EXPECT_FALSE(client.RemoveChannel(m_endpoint));
}

TEST(PluginClientFailureTest, ReportsChannelCreationFailure)
{
    PluginClient client;
    worker::PluginTarget invalidTarget{"instance-a", "invalid-endpoint"};

    const PluginCalculationResult result = client.Calculate(invalidTarget, R"({"input":1})");
    EXPECT_EQ(PluginRpcStatus::kTransportFailure, result.status);
    EXPECT_FALSE(result.errorMessage.empty());
}

TEST(PluginClientFailureTest, HealthyReturnsFalseForUnreachable)
{
    PluginClient client;
    worker::RuntimeToken token{"127.0.0.1:1", "instance-a"};

    EXPECT_FALSE(client.Healthy(token));
}

}  // namespace
}  // namespace dcp
