/**
 * @file PluginRegistrationRpcTest.cpp
 * @brief 临时 legacy metadata 注册适配器测试
 */

#include <memory>
#include <string>

#include <gtest/gtest.h>

#include "Plugin/PluginClient.h"
#include "Plugin/PluginDirectory.h"
#include "Plugin/PluginRegistrationRpc.h"
#include "Plugin/PluginService.h"
#include "plugins/PluginConstants.h"

namespace dcp {
namespace {

constexpr const char* kInstanceId = "550e8400-e29b-41d4-a716-446655440000";
constexpr const char* kEndpoint = "127.0.0.1:9001";

class PluginRegistrationRpcTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_service = std::make_unique<PluginService>(PluginServiceOptions{}, m_directory, m_client);
        m_rpc = std::make_unique<PluginRegistrationRpc>(*m_service);
    }

    dcp::worker::v1::RegisterPluginRequest MakeRequest() const
    {
        dcp::worker::v1::RegisterPluginRequest request;
        request.set_instance_id(kInstanceId);
        request.set_rpc_endpoint(kEndpoint);
        request.set_protocol_version(kPluginProtocolVersion);
        request.set_process_id(12345);
        auto* descriptor = request.mutable_plugin_descriptor();
        descriptor->set_plugin_id(1001);
        descriptor->set_type(dcp::v1::PLUGIN_TYPE_HOST);
        descriptor->set_contract_digest("digest-1001");
        descriptor->mutable_host()->add_capabilities("calculate");
        return request;
    }

    void AddVerifiedRuntime()
    {
        worker::RegisterPluginCommand command;
        command.descriptor.identity.key = {PluginType::kHost, "", 1001};
        command.instanceId = kInstanceId;
        command.rpcEndpoint = kEndpoint;
        ASSERT_TRUE(m_directory.ReplaceVerified(command).IsSuccess());
    }

    PluginDirectory m_directory;
    PluginClient m_client;
    std::unique_ptr<PluginService> m_service;
    std::unique_ptr<PluginRegistrationRpc> m_rpc;
};

TEST_F(PluginRegistrationRpcTest, RejectsInvalidIdentityEndpointAndProtocol)
{
    auto request = MakeRequest();
    request.set_instance_id("invalid");
    dcp::worker::v1::RegisterPluginResponse response;
    m_rpc->RegisterPlugin(nullptr, &request, &response, nullptr);
    EXPECT_EQ(dcp::v1::OPERATION_CODE_INVALID_ARGUMENT, response.status().code());

    request = MakeRequest();
    request.set_rpc_endpoint("no-port");
    response.Clear();
    m_rpc->RegisterPlugin(nullptr, &request, &response, nullptr);
    EXPECT_EQ(dcp::v1::OPERATION_CODE_INVALID_ARGUMENT, response.status().code());

    request = MakeRequest();
    request.set_protocol_version(999);
    response.Clear();
    m_rpc->RegisterPlugin(nullptr, &request, &response, nullptr);
    EXPECT_EQ(dcp::v1::OPERATION_CODE_INVALID_ARGUMENT, response.status().code());
}

TEST_F(PluginRegistrationRpcTest, RejectsMetadataBeforeV2RuntimeVerification)
{
    dcp::worker::v1::RegisterPluginResponse response;
    const auto request = MakeRequest();
    m_rpc->RegisterPlugin(nullptr, &request, &response, nullptr);

    EXPECT_EQ(dcp::v1::OPERATION_CODE_INVALID_ARGUMENT, response.status().code());
    EXPECT_EQ(0U, m_directory.Count());
}

TEST_F(PluginRegistrationRpcTest, EnrichesVerifiedRuntimeMetadata)
{
    AddVerifiedRuntime();
    dcp::worker::v1::RegisterPluginResponse response;
    const auto request = MakeRequest();
    m_rpc->RegisterPlugin(nullptr, &request, &response, nullptr);

    EXPECT_EQ(dcp::v1::OPERATION_CODE_OK, response.status().code());
    const auto instance = m_directory.Find(kInstanceId);
    ASSERT_TRUE(instance.has_value());
    EXPECT_EQ("digest-1001", instance->descriptor.contractDigest);
    EXPECT_EQ(12345, instance->processId);
}

TEST_F(PluginRegistrationRpcTest, EnforcesEndpointAllowlist)
{
    AddVerifiedRuntime();
    m_rpc->SetAllowedEndpointHosts({"10.0.0.0/8"});
    auto request = MakeRequest();
    request.set_rpc_endpoint("192.168.1.1:9001");
    dcp::worker::v1::RegisterPluginResponse response;
    m_rpc->RegisterPlugin(nullptr, &request, &response, nullptr);
    EXPECT_EQ(dcp::v1::OPERATION_CODE_INVALID_ARGUMENT, response.status().code());
}

}  // namespace
}  // namespace dcp
