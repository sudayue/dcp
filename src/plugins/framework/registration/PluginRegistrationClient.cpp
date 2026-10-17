/** @file PluginRegistrationClient.cpp
 * @brief v11 控制面字段和响应版本校验。
 */

#include "PluginRegistrationClient.h"

#include <algorithm>
#include <exception>
#include <stdexcept>
#include <utility>

#include <brpc/channel.h>
#include <brpc/controller.h>

#include "contracts/PluginContract.h"
#include "infra/identity/Uuid.h"
#include "infra/net/Endpoint.h"
#include "plugin_registration_service.pb.h"
#include "transport/ExecutionCodec.h"

namespace dcp {
namespace {

bool InitChannel(const PluginRegistrationClientOptions& options, brpc::Channel& channel)
{
    brpc::ChannelOptions settings;
    settings.protocol = "baidu_std";
    settings.connect_timeout_ms = options.timeout;
    settings.timeout_ms = options.timeout;
    settings.max_retry = 0;
    return channel.Init(options.platformEndpoint.c_str(), &settings) == 0;
}

bool IsValidEndpoint(const std::string& endpoint)
{
    try {
        net::RequireFixed("Plugin endpoint", endpoint);
        return true;
    } catch (const std::exception&) {
        return false;
    }
}

}  // namespace

RegistrationTransport PreparePluginRegistration(
    PluginRegistrationClientOptions options, PluginInstanceAdvertisement instance
)
{
    if (options.timeout <= 0) {
        throw std::invalid_argument("插件注册 RPC 期限必须为正");
    }
    net::RequireFixed("Worker endpoint", options.platformEndpoint);
    if (instance.advertisement.Validate() || !IsValidEndpoint(instance.rpcEndpoint) ||
        !IsValidUuid(instance.instanceId) || instance.instanceName.empty() || instance.instanceName.size() > 128 ||
        std::any_of(instance.instanceName.begin(), instance.instanceName.end(), [](unsigned char value) {
            return value < 32 || value == 127;
        })) {
        throw std::invalid_argument("插件登记实例广告非法");
    }
    common::v11::PluginInstanceAdvertisement registration;
    protocol::v11::WriteInstanceAdvertisement(instance, &registration);
    common::v11::PluginHeartbeatRequest heartbeat;
    heartbeat.set_endpoint(instance.rpcEndpoint);
    heartbeat.set_instance_id(instance.instanceId);
    RegistrationTransport transport;
    transport.registerPlugin = [options, request = std::move(registration)] {
        brpc::Channel channel;
        if (!InitChannel(options, channel)) {
            return RegistrationAttempt{false, false, "初始化 Worker 注册 Channel 失败"};
        }
        common::v11::RegisterPluginResponse response;
        brpc::Controller controller;
        controller.set_timeout_ms(options.timeout);
        node::v11::PluginRegistrationService_Stub stub(&channel);
        stub.RegisterPlugin(&controller, &request, &response, nullptr);
        if (controller.Failed()) {
            return RegistrationAttempt{false, false, controller.ErrorText()};
        }
        return RegistrationAttempt{
            true, response.success(), response.message().substr(0, protocol::v11::kMaxMessageBytes)
        };
    };
    transport.heartbeat = [options = std::move(options), request = std::move(heartbeat)] {
        brpc::Channel channel;
        if (!InitChannel(options, channel)) {
            return RegistrationAttempt{false, false, "初始化 Worker 续租 Channel 失败"};
        }
        common::v11::PluginHeartbeatResponse response;
        brpc::Controller controller;
        controller.set_timeout_ms(options.timeout);
        node::v11::PluginRegistrationService_Stub stub(&channel);
        stub.PluginHeartbeat(&controller, &request, &response, nullptr);
        if (controller.Failed()) {
            return RegistrationAttempt{false, false, controller.ErrorText()};
        }
        return RegistrationAttempt{true, response.registered(), {}};
    };
    return transport;
}
}  // namespace dcp
