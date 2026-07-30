/**
 * @file PluginRegServiceTest.cpp
 * @brief Plugin 注册握手预算与取消测试
 */

#include <chrono>
#include <future>
#include <string>
#include <thread>

#include <gtest/gtest.h>

#include "Plugin/PluginRegService.h"

namespace dcp {
namespace {

class RecordingRegistrationPort final : public PluginRegistrationPort
{
public:
    PluginRegistrationResult Register(const PluginRegistrationClaim& /*claim*/) override
    {
        ++registerCount;
        return {PluginRegistrationStatus::kRegistered, {}, "注册成功", {}};
    }

    bool Renew(const std::string& /*routeKey*/, const std::string& /*instanceId*/,
               std::chrono::milliseconds /*leaseTtl*/) override
    {
        return false;
    }

    bool Unregister(const std::string& /*routeKey*/, const std::string& /*instanceId*/) override { return false; }

    int registerCount = 0;
};

dcp::worker::v1::RegisterPluginRequest MakeRequest()
{
    dcp::worker::v1::RegisterPluginRequest request;
    request.set_route_key("unavailable-plugin");
    request.set_instance_id("11111111-1111-4111-8111-111111111111");
    request.set_rpc_endpoint("127.0.0.1:1");
    request.set_protocol_version(kPluginProtocolVersion);
    request.set_plugin_version("1.0.0");
    request.set_metadata_digest("digest-unavailable-plugin");
    return request;
}

TEST(PluginRegServiceTest, HandshakeStopsAtConfiguredTotalBudget)
{
    RecordingRegistrationPort registrationPort;
    PluginHandshakeOptions options;
    options.maxAttempts = 100;
    options.attemptTimeout = std::chrono::milliseconds(20);
    options.totalBudget = std::chrono::milliseconds(80);
    options.retryDelay = std::chrono::milliseconds(10);
    PluginRegService service(&registrationPort, kDefaultPluginLeaseTtlMs, options);
    const auto request = MakeRequest();
    dcp::worker::v1::RegisterPluginResponse response;

    const auto startedAt = std::chrono::steady_clock::now();
    service.RegisterPlugin(nullptr, &request, &response, nullptr);
    const auto elapsed = std::chrono::steady_clock::now() - startedAt;

    EXPECT_EQ(dcp::v1::OPERATION_CODE_UNAVAILABLE, response.status().code());
    EXPECT_EQ(0, registrationPort.registerCount);
    EXPECT_LT(elapsed, std::chrono::milliseconds(400));
}

TEST(PluginRegServiceTest, CancelInterruptsHandshakeRetryWait)
{
    RecordingRegistrationPort registrationPort;
    PluginHandshakeOptions options;
    options.maxAttempts = 100;
    options.attemptTimeout = std::chrono::milliseconds(20);
    options.totalBudget = std::chrono::seconds(10);
    options.retryDelay = std::chrono::seconds(5);
    PluginRegService service(&registrationPort, kDefaultPluginLeaseTtlMs, options);
    const auto request = MakeRequest();
    dcp::worker::v1::RegisterPluginResponse response;

    auto registration = std::async(std::launch::async, [&service, &request, &response]() {
        service.RegisterPlugin(nullptr, &request, &response, nullptr);
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    service.CancelPendingHandshakes();

    EXPECT_EQ(std::future_status::ready, registration.wait_for(std::chrono::milliseconds(400)));
    registration.get();
    EXPECT_EQ(dcp::v1::OPERATION_CODE_UNAVAILABLE, response.status().code());
    EXPECT_EQ(0, registrationPort.registerCount);
}

TEST(PluginRegServiceTest, HostNegativeOnePluginIdCurrentlyAcceptedByValidation)
{
    // P00-02 基线：当前 Host 用 plugin_id=-1 + 空 model_info 通过字段校验（R03-B04 将改为拒绝）。
    // 到达 handshake（127.0.0.1:1 不可达）后失败，故响应非 INVALID_ARGUMENT 即证明校验通过。
    RecordingRegistrationPort registrationPort;
    PluginHandshakeOptions options;
    options.maxAttempts = 1;
    options.attemptTimeout = std::chrono::milliseconds(10);
    options.totalBudget = std::chrono::milliseconds(10);
    options.retryDelay = std::chrono::milliseconds(0);
    PluginRegService service(&registrationPort, kDefaultPluginLeaseTtlMs, options);

    auto request = MakeRequest();
    auto* metadata = request.mutable_compatibility_metadata();
    metadata->set_plugin_type("host");
    metadata->set_plugin_id(-1);
    metadata->set_model_info("");

    dcp::worker::v1::RegisterPluginResponse response;
    service.RegisterPlugin(nullptr, &request, &response, nullptr);

    EXPECT_NE(dcp::v1::OPERATION_CODE_INVALID_ARGUMENT, response.status().code());
}

TEST(PluginRegServiceTest, HostPositivePluginIdCurrentlyRejectedByValidation)
{
    // P00-02 基线：当前 Host 要求 plugin_id==-1，正数 plugin_id 被字段校验拒绝（R03-B04 将改为要求正数）。
    RecordingRegistrationPort registrationPort;
    PluginHandshakeOptions options;
    options.maxAttempts = 1;
    options.attemptTimeout = std::chrono::milliseconds(10);
    options.totalBudget = std::chrono::milliseconds(10);
    options.retryDelay = std::chrono::milliseconds(0);
    PluginRegService service(&registrationPort, kDefaultPluginLeaseTtlMs, options);

    auto request = MakeRequest();
    auto* metadata = request.mutable_compatibility_metadata();
    metadata->set_plugin_type("host");
    metadata->set_plugin_id(20);
    metadata->set_model_info("");

    dcp::worker::v1::RegisterPluginResponse response;
    service.RegisterPlugin(nullptr, &request, &response, nullptr);

    EXPECT_EQ(dcp::v1::OPERATION_CODE_INVALID_ARGUMENT, response.status().code());
    EXPECT_EQ(0, registrationPort.registerCount);
}

}  // namespace
}  // namespace dcp
