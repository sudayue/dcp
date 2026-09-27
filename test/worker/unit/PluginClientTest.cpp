/**
 * @file PluginClientTest.cpp
 * @brief Worker 到 Plugin v2 客户端测试
 */

#include <array>
#include <atomic>
#include <chrono>
#include <string>
#include <thread>

#include <brpc/closure_guard.h>
#include <brpc/controller.h>
#include <brpc/errno.pb.h>
#include <brpc/server.h>
#include <gtest/gtest.h>

#include "Plugin/PluginClient.h"
#include "plugin_runtime_v2.pb.h"
#include "../../support/AsyncExecution.h"

namespace dcp {
namespace {

class FakeRuntime final : public dcp::plugin::v2::PluginRuntimeV2Service
{
public:
    void Probe(google::protobuf::RpcController*, const dcp::plugin::v2::ProbeRequest*,
               dcp::plugin::v2::ProbeResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard doneGuard(done);
        response->mutable_plugin()->set_type(m_type);
        response->mutable_plugin()->set_subtype("acoustic");
        response->mutable_plugin()->set_id(12);
        response->mutable_plugin()->set_name(m_name);
        response->set_instance_id(m_instanceId);
    }

    void Calculate(google::protobuf::RpcController* controller, const dcp::plugin::v2::PluginCalculateRequest* request,
                   dcp::plugin::v2::PluginCalculateResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard doneGuard(done);
        m_calculateCalls.fetch_add(1, std::memory_order_relaxed);
        if (m_release.valid()) {
            m_entered.set_value();
            m_release.wait();
        }
        if (m_calculateDelayMs > 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(m_calculateDelayMs));
        }
        response->set_success(m_success);
        response->set_data(request->data());
        response->set_message(m_message);
        response->set_error_code(m_responseErrorCode);
        if (m_errorCode != 0) {
            static_cast<brpc::Controller*>(controller)->SetFailed(m_errorCode, "注入 RPC 错误");
        }
        if (m_dropResponse) {
            static_cast<brpc::Controller*>(controller)->SetFailed(brpc::EEOF, "模拟连接断开");
        }
    }

    bool Start()
    {
        return m_server.AddService(this, brpc::SERVER_DOESNT_OWN_SERVICE) == 0 &&
               m_server.Start("127.0.0.1:0", nullptr) == 0;
    }

    void Stop()
    {
        m_server.Stop(0);
        m_server.Join();
    }

    std::string Endpoint() const { return "127.0.0.1:" + std::to_string(m_server.listen_address().port); }

    dcp::common::v2::Plugin::Type m_type = dcp::common::v2::Plugin::MODEL;
    std::string m_name = "Bellhop 声场模型";
    std::string m_instanceId = "plugin-instance";
    int m_errorCode = 0;
    bool m_success = true;
    dcp::plugin::v2::PluginCalculateResponse::ErrorCode m_responseErrorCode =
        dcp::plugin::v2::PluginCalculateResponse::UNSPECIFIED;
    bool m_dropResponse = false;
    int m_calculateDelayMs = 0;
    std::shared_future<void> m_release;
    std::promise<void> m_entered;
    std::string m_message = "ok";
    std::atomic<int> m_calculateCalls{0};

private:
    brpc::Server m_server;
};

class PluginClientTest : public ::testing::Test
{
protected:
    void SetUp() override { ASSERT_TRUE(m_runtime.Start()); }
    void TearDown() override { m_runtime.Stop(); }

    FakeRuntime m_runtime;
};

TEST_F(PluginClientTest, ProbeReturnsLogicalAndRuntimeIdentity)
{
    PluginClient client;
    const auto result = client.Probe(m_runtime.Endpoint());
    EXPECT_TRUE(result.transportSucceeded);
    EXPECT_TRUE(result.message.empty());
    EXPECT_EQ((PluginKey{PluginType::kModel, "acoustic", 12}), result.plugin.key);
    EXPECT_EQ("Bellhop 声场模型", result.plugin.name);
    EXPECT_EQ("plugin-instance", result.instanceId);
}

TEST_F(PluginClientTest, ProbeRejectsInvalidIdentity)
{
    m_runtime.m_type = dcp::common::v2::Plugin::UNSPECIFIED;
    PluginClient client;
    const auto result = client.Probe(m_runtime.Endpoint());
    EXPECT_TRUE(result.transportSucceeded);
    EXPECT_FALSE(result.message.empty());
}

TEST_F(PluginClientTest, CalculateMapsSuccessAndBusinessRejection)
{
    using execution_contract::ExecutionCode;
    PluginClient client;
    worker::PluginTarget target{"plugin-instance", m_runtime.Endpoint()};
    const auto success = test::Calculate(client, target, R"({"input":1})");
    EXPECT_EQ(ExecutionCode::kSucceeded, success.Code());
    EXPECT_EQ(R"({"input":1})", success.ResultJson());

    m_runtime.m_success = false;
    m_runtime.m_message = "插件拒绝";
    const auto rejected = test::Calculate(client, target, "{}");
    EXPECT_EQ(ExecutionCode::kExecutionFailed, rejected.Code());
    EXPECT_EQ("插件拒绝", rejected.Message());
}

TEST_F(PluginClientTest, CalculatePrefersNewErrorCodeAndRejectsConflictingFields)
{
    using execution_contract::ExecutionCode;
    PluginClient client;
    worker::PluginTarget target{"plugin-instance", m_runtime.Endpoint()};

    m_runtime.m_success = false;
    m_runtime.m_responseErrorCode = dcp::plugin::v2::PluginCalculateResponse::TIMEOUT;
    EXPECT_EQ(ExecutionCode::kTimeout, test::Calculate(client, target, "{}").Code());

    m_runtime.m_success = true;
    EXPECT_EQ(ExecutionCode::kInternal, test::Calculate(client, target, "{}").Code());
}

TEST_F(PluginClientTest, CalculateMapsEveryWireErrorCode)
{
    using ProtoResponse = dcp::plugin::v2::PluginCalculateResponse;
    using execution_contract::ExecutionCode;
    const std::array<std::pair<ProtoResponse::ErrorCode, ExecutionCode>, 7> cases{{
        {ProtoResponse::INSTANCE_MISMATCH, ExecutionCode::kInstanceMismatch},
        {ProtoResponse::INVALID_ARGUMENT, ExecutionCode::kInvalidArgument},
        {ProtoResponse::NOT_FOUND, ExecutionCode::kNotFound},
        {ProtoResponse::UNAVAILABLE, ExecutionCode::kUnavailable},
        {ProtoResponse::EXECUTION_FAILED, ExecutionCode::kExecutionFailed},
        {ProtoResponse::TIMEOUT, ExecutionCode::kTimeout},
        {ProtoResponse::INTERNAL_ERROR, ExecutionCode::kInternal},
    }};
    PluginClient client;
    m_runtime.m_success = false;
    for (const auto& [wireCode, executionCode] : cases) {
        m_runtime.m_responseErrorCode = wireCode;
        EXPECT_EQ(executionCode,
                  test::Calculate(client, worker::PluginTarget{"plugin-instance", m_runtime.Endpoint()}, "{}").Code());
    }
}

TEST_F(PluginClientTest, CalculateTransportFailureIsNotRetried)
{
    m_runtime.m_dropResponse = true;
    PluginClient client;
    const auto result = test::Calculate(client, worker::PluginTarget{"plugin-instance", m_runtime.Endpoint()}, "{}");
    EXPECT_EQ(execution_contract::ExecutionCode::kTransportFailure, result.Code());
    EXPECT_EQ(1, m_runtime.m_calculateCalls.load(std::memory_order_relaxed));
}

TEST_F(PluginClientTest, LimitsAndServerErrorsAreNotConnectionFailures)
{
    PluginClient client;
    for (const int errorCode : {brpc::ELIMIT, brpc::EOVERCROWDED, brpc::EINTERNAL, brpc::EREQUEST}) {
        m_runtime.m_errorCode = errorCode;
        const auto result =
            test::Calculate(client, worker::PluginTarget{"plugin-instance", m_runtime.Endpoint()}, "{}");
        EXPECT_EQ(execution_contract::ExecutionCode::kUnavailable, result.Code());
        EXPECT_EQ(1U, client.ChannelCount());
    }
    EXPECT_EQ(4, m_runtime.m_calculateCalls.load());
}

TEST_F(PluginClientTest, SlowCalculateMapsToTimeoutNotTransportFailure)
{
    m_runtime.m_calculateDelayMs = 300;
    PluginClientOptions options;
    options.rpcTimeoutMs = 50;
    PluginClient client(options);
    const auto result = test::Calculate(client, worker::PluginTarget{"plugin-instance", m_runtime.Endpoint()}, "{}");
    EXPECT_EQ(execution_contract::ExecutionCode::kTimeout, result.Code());
    EXPECT_FALSE(result.Message().empty());
}

TEST(PluginClientStandaloneTest, UnreachableEndpointReturnsTransportFailure)
{
    PluginClientOptions options;
    options.connectTimeoutMs = 20;
    options.rpcTimeoutMs = 20;
    options.probeTimeout = std::chrono::milliseconds(20);
    PluginClient client(options);
    EXPECT_FALSE(client.Probe("127.0.0.1:1").transportSucceeded);
    EXPECT_EQ(execution_contract::ExecutionCode::kTransportFailure,
              test::Calculate(client, worker::PluginTarget{"plugin-instance", "127.0.0.1:1"}, "{}").Code());
}

TEST_F(PluginClientTest, AsyncCallOwnsInputAndSurvivesClientDestruction)
{
    std::promise<void> release;
    m_runtime.m_release = release.get_future().share();
    auto client = std::make_unique<PluginClient>();
    std::string input = R"({"original":true})";
    auto result = test::StartCalculate(*client, worker::PluginTarget{"plugin-instance", m_runtime.Endpoint()}, input);
    m_runtime.m_entered.get_future().wait();
    EXPECT_EQ(std::future_status::timeout, result.wait_for(std::chrono::milliseconds(0)));
    input.clear();
    client->ClearChannels();
    client.reset();
    release.set_value();
    EXPECT_EQ(R"({"original":true})", result.get().ResultJson());
}

}  // namespace
}  // namespace dcp
