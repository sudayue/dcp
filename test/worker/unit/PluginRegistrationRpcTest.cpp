/**
 * @file PluginRegistrationRpcTest.cpp
 * @brief PluginRegistrationRpc Proto 适配器单元测试
 */

#include <string>

#include <gtest/gtest.h>

#include "Plugin/PluginClient.h"
#include "Plugin/PluginDirectory.h"
#include "Plugin/PluginRegistrationRpc.h"
#include "Plugin/PluginService.h"

namespace dcp {
namespace {

constexpr const char* kValidUuid = "550e8400-e29b-41d4-a716-446655440000";
constexpr const char* kValidUuid2 = "6ba7b810-9dad-11d1-80b4-00c04fd430c8";

class PluginRegistrationRpcTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        PluginServiceOptions options;
        options.probeInterval = std::chrono::milliseconds(60000);
        options.failureThreshold = 3;
        options.leaseTtlMs = 30000;
        m_service = std::make_unique<PluginService>(options, m_directory, m_client);
        m_rpc = std::make_unique<PluginRegistrationRpc>(*m_service, 30000);
    }

    void TearDown() override
    {
        m_service->Stop();
    }

    dcp::worker::v1::RegisterPluginRequest MakeRegisterRequest(const std::string& instanceId,
                                                                const std::string& endpoint)
    {
        dcp::worker::v1::RegisterPluginRequest request;
        request.set_instance_id(instanceId);
        request.set_rpc_endpoint(endpoint);
        request.set_protocol_version(kPluginProtocolVersion);
        request.set_process_id(12345);
        auto* descriptor = request.mutable_plugin_descriptor();
        descriptor->set_plugin_id(1001);
        descriptor->set_type(dcp::v1::PLUGIN_TYPE_HOST);
        descriptor->set_contract_digest("digest-1001");
        descriptor->mutable_host()->add_capabilities("calculate");
        return request;
    }

    PluginDirectory m_directory;
    PluginClient m_client;
    std::unique_ptr<PluginService> m_service;
    std::unique_ptr<PluginRegistrationRpc> m_rpc;
};

TEST_F(PluginRegistrationRpcTest, RegisterRejectsEmptyInstanceId)
{
    auto request = MakeRegisterRequest("", "127.0.0.1:9001");
    dcp::worker::v1::RegisterPluginResponse response;
    m_rpc->RegisterPlugin(nullptr, &request, &response, nullptr);

    EXPECT_EQ(dcp::v1::OPERATION_CODE_INVALID_ARGUMENT, response.status().code());
}

TEST_F(PluginRegistrationRpcTest, RegisterRejectsInvalidUuid)
{
    auto request = MakeRegisterRequest("not-a-uuid", "127.0.0.1:9001");
    dcp::worker::v1::RegisterPluginResponse response;
    m_rpc->RegisterPlugin(nullptr, &request, &response, nullptr);

    EXPECT_EQ(dcp::v1::OPERATION_CODE_INVALID_ARGUMENT, response.status().code());
}

TEST_F(PluginRegistrationRpcTest, RegisterRejectsEmptyEndpoint)
{
    auto request = MakeRegisterRequest(kValidUuid, "");
    dcp::worker::v1::RegisterPluginResponse response;
    m_rpc->RegisterPlugin(nullptr, &request, &response, nullptr);

    EXPECT_EQ(dcp::v1::OPERATION_CODE_INVALID_ARGUMENT, response.status().code());
}

TEST_F(PluginRegistrationRpcTest, RegisterRejectsInvalidEndpointFormat)
{
    auto request = MakeRegisterRequest(kValidUuid, "no-port");
    dcp::worker::v1::RegisterPluginResponse response;
    m_rpc->RegisterPlugin(nullptr, &request, &response, nullptr);

    EXPECT_EQ(dcp::v1::OPERATION_CODE_INVALID_ARGUMENT, response.status().code());
}

TEST_F(PluginRegistrationRpcTest, RegisterRejectsWrongProtocolVersion)
{
    auto request = MakeRegisterRequest(kValidUuid, "127.0.0.1:9001");
    request.set_protocol_version(999);
    dcp::worker::v1::RegisterPluginResponse response;
    m_rpc->RegisterPlugin(nullptr, &request, &response, nullptr);

    EXPECT_EQ(dcp::v1::OPERATION_CODE_INVALID_ARGUMENT, response.status().code());
}

TEST_F(PluginRegistrationRpcTest, RegisterRejectsDisallowedEndpoint)
{
    m_rpc->SetAllowedEndpointHosts({"10.0.0.0/8"});
    auto request = MakeRegisterRequest(kValidUuid, "192.168.1.1:9001");
    dcp::worker::v1::RegisterPluginResponse response;
    m_rpc->RegisterPlugin(nullptr, &request, &response, nullptr);

    EXPECT_EQ(dcp::v1::OPERATION_CODE_INVALID_ARGUMENT, response.status().code());
}

TEST_F(PluginRegistrationRpcTest, RegisterRejectsMissingDescriptor)
{
    dcp::worker::v1::RegisterPluginRequest request;
    request.set_instance_id(kValidUuid);
    request.set_rpc_endpoint("127.0.0.1:9001");
    request.set_protocol_version(kPluginProtocolVersion);
    dcp::worker::v1::RegisterPluginResponse response;
    m_rpc->RegisterPlugin(nullptr, &request, &response, nullptr);

    EXPECT_EQ(dcp::v1::OPERATION_CODE_INVALID_ARGUMENT, response.status().code());
}

TEST_F(PluginRegistrationRpcTest, RenewLeaseRejectsInvalidInstanceId)
{
    dcp::worker::v1::RenewLeaseRequest request;
    request.set_instance_id("bad-id");
    dcp::worker::v1::RenewLeaseResponse response;
    m_rpc->RenewLease(nullptr, &request, &response, nullptr);

    EXPECT_EQ(dcp::v1::OPERATION_CODE_INVALID_ARGUMENT, response.status().code());
}

TEST_F(PluginRegistrationRpcTest, RenewLeaseRejectsUnknownInstance)
{
    dcp::worker::v1::RenewLeaseRequest request;
    request.set_instance_id(kValidUuid);
    dcp::worker::v1::RenewLeaseResponse response;
    m_rpc->RenewLease(nullptr, &request, &response, nullptr);

    EXPECT_EQ(dcp::v1::OPERATION_CODE_NOT_FOUND, response.status().code());
}

TEST_F(PluginRegistrationRpcTest, UnregisterRejectsInvalidInstanceId)
{
    dcp::worker::v1::UnregisterPluginRequest request;
    request.set_instance_id("");
    dcp::worker::v1::UnregisterPluginResponse response;
    m_rpc->UnregisterPlugin(nullptr, &request, &response, nullptr);

    EXPECT_EQ(dcp::v1::OPERATION_CODE_INVALID_ARGUMENT, response.status().code());
}

TEST_F(PluginRegistrationRpcTest, UnregisterRejectsUnknownInstance)
{
    dcp::worker::v1::UnregisterPluginRequest request;
    request.set_instance_id(kValidUuid);
    dcp::worker::v1::UnregisterPluginResponse response;
    m_rpc->UnregisterPlugin(nullptr, &request, &response, nullptr);

    EXPECT_EQ(dcp::v1::OPERATION_CODE_NOT_FOUND, response.status().code());
}

}  // namespace
}  // namespace dcp
