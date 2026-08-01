/**
 * @file ProtocolV12ContractTest.cpp
 * @brief V1.2 协议增量字段序列化/反序列化与旧字段兼容测试
 */

#include <gtest/gtest.h>

#include "plugin_descriptor.pb.h"
#include "plugin_registration.pb.h"
#include "plugin_runtime.pb.h"
#include "worker_control.pb.h"

#include "Protocol/PluginDescriptorValidation.h"
#include "Protocol/ProtocolValidation.h"

namespace {

TEST(ProtocolV12Contract, ModelDescriptorModelInfoJsonRoundTrip)
{
    dcp::v1::ModelDescriptor model;
    model.set_algorithm("bellhop");
    model.set_model_info_json(R"({"depth":100})");

    std::string serialized;
    ASSERT_TRUE(model.SerializeToString(&serialized));

    dcp::v1::ModelDescriptor parsed;
    ASSERT_TRUE(parsed.ParseFromString(serialized));
    EXPECT_EQ(parsed.algorithm(), "bellhop");
    EXPECT_EQ(parsed.model_info_json(), R"({"depth":100})");
}

TEST(ProtocolV12Contract, PluginDescriptorContractDigestRoundTrip)
{
    dcp::v1::PluginDescriptor descriptor;
    descriptor.set_plugin_id(42);
    descriptor.set_type(dcp::v1::PLUGIN_TYPE_MODEL);
    descriptor.set_contract_digest("sha256:abc123");
    descriptor.mutable_model()->set_algorithm("bellhop");

    std::string serialized;
    ASSERT_TRUE(descriptor.SerializeToString(&serialized));

    dcp::v1::PluginDescriptor parsed;
    ASSERT_TRUE(parsed.ParseFromString(serialized));
    EXPECT_EQ(parsed.plugin_id(), 42);
    EXPECT_EQ(parsed.contract_digest(), "sha256:abc123");
    EXPECT_EQ(parsed.model().algorithm(), "bellhop");
}

TEST(ProtocolV12Contract, RegisterPluginRequestProcessIdRoundTrip)
{
    dcp::worker::v1::RegisterPluginRequest request;
    request.set_instance_id("inst-1");
    request.set_rpc_endpoint("127.0.0.1:9000");
    request.set_process_id(12345);

    std::string serialized;
    ASSERT_TRUE(request.SerializeToString(&serialized));

    dcp::worker::v1::RegisterPluginRequest parsed;
    ASSERT_TRUE(parsed.ParseFromString(serialized));
    EXPECT_EQ(parsed.process_id(), 12345);
    EXPECT_EQ(parsed.instance_id(), "inst-1");
}

TEST(ProtocolV12Contract, PluginInstanceSnapshotProcessIdRoundTrip)
{
    dcp::v1::PluginInstanceSnapshot snapshot;
    snapshot.set_instance_id("inst-2");
    snapshot.set_process_id(99);

    std::string serialized;
    ASSERT_TRUE(snapshot.SerializeToString(&serialized));

    dcp::v1::PluginInstanceSnapshot parsed;
    ASSERT_TRUE(parsed.ParseFromString(serialized));
    EXPECT_EQ(parsed.process_id(), 99);
}

TEST(ProtocolV12Contract, HandshakeContractDigestRoundTrip)
{
    dcp::plugin::v1::PluginHandshakeRequest request;
    request.set_protocol_version(1);
    request.set_expected_instance_id("inst-3");
    request.set_expected_contract_digest("sha256:def456");

    std::string serialized;
    ASSERT_TRUE(request.SerializeToString(&serialized));

    dcp::plugin::v1::PluginHandshakeRequest parsed;
    ASSERT_TRUE(parsed.ParseFromString(serialized));
    EXPECT_EQ(parsed.expected_contract_digest(), "sha256:def456");

    dcp::plugin::v1::PluginHandshakeResponse response;
    response.set_instance_id("inst-3");
    response.set_contract_digest("sha256:def456");

    std::string responseSerialized;
    ASSERT_TRUE(response.SerializeToString(&responseSerialized));

    dcp::plugin::v1::PluginHandshakeResponse parsedResponse;
    ASSERT_TRUE(parsedResponse.ParseFromString(responseSerialized));
    EXPECT_EQ(parsedResponse.contract_digest(), "sha256:def456");
}

TEST(ProtocolV12Contract, ReservedFieldsRemovedFromRegisterAndHandshake)
{
    // 旧字段已 reserved，验证新合约字段正常工作
    dcp::worker::v1::RegisterPluginRequest request;
    request.set_instance_id("inst-001");
    request.set_rpc_endpoint("127.0.0.1:9000");
    request.set_protocol_version(3);
    request.mutable_plugin_descriptor()->set_plugin_id(1);
    request.mutable_plugin_descriptor()->set_contract_digest("sha256:new");

    EXPECT_EQ(request.instance_id(), "inst-001");
    EXPECT_EQ(request.rpc_endpoint(), "127.0.0.1:9000");
    EXPECT_EQ(request.plugin_descriptor().contract_digest(), "sha256:new");

    dcp::plugin::v1::PluginHandshakeRequest handshake;
    handshake.set_protocol_version(3);
    handshake.set_expected_instance_id("inst-001");
    handshake.set_expected_contract_digest("sha256:new");

    EXPECT_EQ(handshake.expected_instance_id(), "inst-001");
    EXPECT_EQ(handshake.expected_contract_digest(), "sha256:new");
}

TEST(ProtocolV12Contract, ExtractContractDigestFromValidDescriptor)
{
    dcp::v1::PluginDescriptor descriptor;
    descriptor.set_plugin_id(1);
    descriptor.set_type(dcp::v1::PLUGIN_TYPE_MODEL);
    descriptor.set_contract_digest("sha256:abc");
    descriptor.mutable_model()->set_algorithm("bellhop");

    auto digest = dcp::ExtractContractDigest(descriptor);
    ASSERT_TRUE(digest.has_value());
    EXPECT_EQ(*digest, "sha256:abc");
}

TEST(ProtocolV12Contract, ExtractContractDigestFromInvalidDescriptor)
{
    dcp::v1::PluginDescriptor descriptor;
    descriptor.set_plugin_id(0);

    auto digest = dcp::ExtractContractDigest(descriptor);
    EXPECT_FALSE(digest.has_value());
}

TEST(ProtocolV12Contract, ExtractModelInfoJsonFromModelDescriptor)
{
    dcp::v1::PluginDescriptor descriptor;
    descriptor.set_plugin_id(1);
    descriptor.set_type(dcp::v1::PLUGIN_TYPE_MODEL);
    descriptor.mutable_model()->set_algorithm("bellhop");
    descriptor.mutable_model()->set_model_info_json(R"({"freq":200})");

    auto info = dcp::ExtractModelInfoJson(descriptor);
    ASSERT_TRUE(info.has_value());
    EXPECT_EQ(*info, R"({"freq":200})");
}

TEST(ProtocolV12Contract, ExtractModelInfoJsonFromHostDescriptor)
{
    dcp::v1::PluginDescriptor descriptor;
    descriptor.set_plugin_id(2);
    descriptor.set_type(dcp::v1::PLUGIN_TYPE_HOST);
    descriptor.mutable_host()->add_capabilities("cap1");

    auto info = dcp::ExtractModelInfoJson(descriptor);
    EXPECT_FALSE(info.has_value());
}

TEST(ProtocolV12Contract, ProcessIdValidation)
{
    EXPECT_TRUE(dcp::IsValidProcessId(1));
    EXPECT_TRUE(dcp::IsValidProcessId(999999));
    EXPECT_FALSE(dcp::IsValidProcessId(0));
    EXPECT_FALSE(dcp::IsValidProcessId(-1));
}

TEST(ProtocolV12Contract, RouteKeyGeneration)
{
    dcp::v1::PluginDescriptor model;
    model.set_plugin_id(7);
    model.set_type(dcp::v1::PLUGIN_TYPE_MODEL);
    model.mutable_model()->set_algorithm("bellhop");

    auto routeKey = dcp::BuildPluginRouteKey(model);
    ASSERT_TRUE(routeKey.has_value());
    EXPECT_EQ(*routeKey, "model/7");

    dcp::v1::PluginDescriptor host;
    host.set_plugin_id(3);
    host.set_type(dcp::v1::PLUGIN_TYPE_HOST);
    host.mutable_host()->add_capabilities("cap");

    auto hostRouteKey = dcp::BuildPluginRouteKey(host);
    ASSERT_TRUE(hostRouteKey.has_value());
    EXPECT_EQ(*hostRouteKey, "host/3");
}

TEST(ProtocolV12Contract, InvalidPluginIdRejectsRouteKey)
{
    dcp::v1::PluginDescriptor descriptor;
    descriptor.set_plugin_id(0);
    descriptor.set_type(dcp::v1::PLUGIN_TYPE_MODEL);
    descriptor.mutable_model()->set_algorithm("bellhop");

    EXPECT_FALSE(dcp::BuildPluginRouteKey(descriptor).has_value());

    descriptor.set_plugin_id(-1);
    EXPECT_FALSE(dcp::BuildPluginRouteKey(descriptor).has_value());
}

}  // namespace
