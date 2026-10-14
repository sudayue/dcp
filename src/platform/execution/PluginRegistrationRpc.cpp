
#include "PluginRegistrationRpc.h"

#include <exception>
#include <mutex>
#include <utility>

#include <brpc/closure_guard.h>
#include <bthread/mutex.h>

#include "infra/identity/Uuid.h"
#include "infra/net/Endpoint.h"
#include "transport/ExecutionCodec.h"

namespace dcp {
struct PluginRegistrationRpc::EndpointPolicy
{
    bthread::Mutex mutex;
    std::shared_ptr<const std::vector<std::string>> hosts = std::make_shared<const std::vector<std::string>>();
};

PluginRegistrationRpc::PluginRegistrationRpc(PluginService& service)
    : m_service(service)
    , m_endpointPolicy(std::make_unique<EndpointPolicy>())
{
}

PluginRegistrationRpc::~PluginRegistrationRpc() = default;

void PluginRegistrationRpc::SetAllowedEndpointHosts(std::vector<std::string> allowedHosts)
{
    auto snapshot = std::make_shared<const std::vector<std::string>>(std::move(allowedHosts));
    std::lock_guard<bthread::Mutex> lock(m_endpointPolicy->mutex);
    m_endpointPolicy->hosts = std::move(snapshot);
}

std::shared_ptr<const std::vector<std::string>> PluginRegistrationRpc::AllowedHosts() const
{
    std::lock_guard<bthread::Mutex> lock(m_endpointPolicy->mutex);
    return m_endpointPolicy->hosts;
}

std::optional<node_execution::RegisterPluginCommand> PluginRegistrationRpc::Decode(
    const common::v10::PluginInstanceAdvertisement& request, std::string& error
) const
{
    auto instance = protocol::v10::ReadInstanceAdvertisement(request, error);
    if (!instance) {
        return std::nullopt;
    }
    if (!net::IsAdvertisedEndpointAllowed(instance->rpcEndpoint, *AllowedHosts())) {
        error = "插件实例端点未在允许范围内";
        return std::nullopt;
    }
    node_execution::RegisterPluginCommand command;
    command.descriptor = std::move(instance->advertisement.definition);
    command.policy = std::move(instance->advertisement.capabilities);
    command.instanceId = std::move(instance->instanceId);
    command.instanceName = std::move(instance->instanceName);
    command.rpcEndpoint = std::move(instance->rpcEndpoint);
    return command;
}

void PluginRegistrationRpc::RegisterPlugin(
    google::protobuf::RpcController*, const common::v10::PluginInstanceAdvertisement* request,
    common::v10::RegisterPluginResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);

    try {
        const auto state = m_service.GetState();
        if (state == PluginServiceState::kStopping || state == PluginServiceState::kStopped) {
            response->set_message("Worker 插件目录正在停止");
            return;
        }
        std::string error;
        const auto command = Decode(*request, error);
        if (!command) {
            response->set_message(error);
            return;
        }
        const auto result = m_service.RegisterPlugin(*command);
        response->set_success(result.IsSuccess());
        response->set_message(result.message.substr(0, protocol::v10::kMaxMessageBytes));
    } catch (const std::exception& error) {
        response->set_message(std::string("插件登记异常：") + error.what());
    } catch (...) {
        response->set_message("插件登记发生未知异常");
    }
}

void PluginRegistrationRpc::PluginHeartbeat(
    google::protobuf::RpcController*, const common::v10::PluginHeartbeatRequest* request,
    common::v10::PluginHeartbeatResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);

    if (!IsValidUuid(request->instance_id()) || !net::IsValidAdvertisedEndpoint(request->endpoint()) ||
        !net::IsAdvertisedEndpointAllowed(request->endpoint(), *AllowedHosts())) {
        return;
    }
    const auto state = m_service.GetState();
    if (state != PluginServiceState::kStopping && state != PluginServiceState::kStopped) {
        response->set_registered(m_service.Touch({request->endpoint(), request->instance_id()}));
    }
}
}  // namespace dcp
