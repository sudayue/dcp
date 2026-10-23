/** @file PluginRegistrationClient.cpp
 * @brief v14 登记广告、续租消息的线上适配及有限响应读取。
 */

#include "PluginRegistrationClient.h"

#include <utility>

#include <brpc/channel.h>
#include <brpc/controller.h>

#include "contracts/PluginContract.h"
#include "dcp/ProtocolNamespaces.h"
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

}  // namespace

RegistrationTransport PreparePluginRegistration(
    PluginRegistrationClientOptions options, PluginInstanceAdvertisement instance
)
{
    rpc::common::PluginInstanceAdvertisement registration;
    protocol::WriteInstanceAdvertisement(instance, &registration);
    rpc::common::PluginHeartbeatRequest heartbeat;
    heartbeat.set_endpoint(instance.rpcEndpoint);
    heartbeat.set_instance_id(instance.instanceId);
    RegistrationTransport transport;
    transport.registerPlugin = [options, request = std::move(registration)] {
        brpc::Channel channel;
        if (!InitChannel(options, channel)) {
            RegistrationAttempt attempt;
            attempt.message = "初始化 Platform 注册 Channel 失败";
            return attempt;
        }
        rpc::common::RegisterPluginResponse response;
        brpc::Controller controller;
        rpc::node::PluginRegistrationService_Stub stub(&channel);
        stub.RegisterPlugin(&controller, &request, &response, nullptr);
        if (controller.Failed()) {
            RegistrationAttempt attempt;
            attempt.message = controller.ErrorText();
            return attempt;
        }
        RegistrationAttempt attempt;
        attempt.transportSucceeded = true;
        attempt.accepted = response.success();
        attempt.message = response.message().substr(0, protocol::kMaxMessageBytes);
        return attempt;
    };
    transport.heartbeat = [options = std::move(options), request = std::move(heartbeat)] {
        brpc::Channel channel;
        if (!InitChannel(options, channel)) {
            RegistrationAttempt attempt;
            attempt.message = "初始化 Platform 续租 Channel 失败";
            return attempt;
        }
        rpc::common::PluginHeartbeatResponse response;
        brpc::Controller controller;
        rpc::node::PluginRegistrationService_Stub stub(&channel);
        stub.PluginHeartbeat(&controller, &request, &response, nullptr);
        if (controller.Failed()) {
            RegistrationAttempt attempt;
            attempt.message = controller.ErrorText();
            return attempt;
        }
        RegistrationAttempt attempt;
        attempt.transportSucceeded = true;
        attempt.accepted = response.registered();
        return attempt;
    };
    return transport;
}
}  // namespace dcp
