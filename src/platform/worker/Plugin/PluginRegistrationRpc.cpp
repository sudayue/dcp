#include "PluginRegistrationRpc.h"

#include <algorithm>
#include <exception>
#include <mutex>
#include <utility>

#include <brpc/closure_guard.h>
#include <bthread/mutex.h>

#include "Identity/Uuid.h"
#include "Net/Endpoint.h"
#include "common/Protocol/ExecutionV3Codec.h"

namespace dcp {
struct PluginRegistrationRpc::EndpointPolicy
{
    bthread::Mutex mutex;
    std::shared_ptr<const std::vector<std::string>> hosts = std::make_shared<const std::vector<std::string>>();
};

PluginRegistrationRpc::PluginRegistrationRpc(PluginService& service, PluginProbeFunction probe)
    : m_service(service)
    , m_registration(service, std::move(probe))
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

std::optional<worker::RegisterPluginCommand> PluginRegistrationRpc::Decode(
    const worker::v3::RegisterPluginRequest& request, std::string& error) const
{
    if (request.protocol_version() != protocol::kExecutionProtocolVersion || !request.has_plugin()) {
        error = "登记协议版本不受支持或缺少插件描述";
        return std::nullopt;
    }
    if (!IsValidUuid(request.instance_id()) || !net::IsValidAdvertisedEndpoint(request.endpoint()) ||
        !net::IsAdvertisedEndpointAllowed(request.endpoint(), *AllowedHosts())) {
        error = "实例 UUID 或端点无效、未在允许范围内";
        return std::nullopt;
    }
    const auto& name = request.instance_name();
    if (name.empty() || name.size() > 128 ||
        std::any_of(name.begin(), name.end(), [](unsigned char value) { return value < 32 || value == 127; })) {
        error = "实例展示名称无效";
        return std::nullopt;
    }
    auto descriptor = protocol::ReadDescriptor(request.plugin(), error);
    if (!descriptor) {
        return std::nullopt;
    }
    worker::RegisterPluginCommand command;
    command.descriptor = std::move(*descriptor);
    command.instanceId = request.instance_id();
    command.instanceName = name;
    command.rpcEndpoint = request.endpoint();
    return command;
}

void PluginRegistrationRpc::RegisterPlugin(google::protobuf::RpcController*,
                                           const worker::v3::RegisterPluginRequest* request,
                                           worker::v3::RegisterPluginResponse* response,
                                           google::protobuf::Closure* done)
{
    brpc::ClosureGuard guard(done);
    response->set_protocol_version(protocol::kExecutionProtocolVersion);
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
        const auto result = m_registration.Register(*command);
        response->set_success(result.accepted);
        response->set_message(result.message.substr(0, protocol::kMaxMessageBytes));
    } catch (const std::exception& error) {
        response->set_message(std::string("插件登记异常：") + error.what());
    } catch (...) {
        response->set_message("插件登记发生未知异常");
    }
}

void PluginRegistrationRpc::PluginHeartbeat(google::protobuf::RpcController*,
                                            const worker::v3::PluginHeartbeatRequest* request,
                                            worker::v3::PluginHeartbeatResponse* response,
                                            google::protobuf::Closure* done)
{
    brpc::ClosureGuard guard(done);
    response->set_protocol_version(protocol::kExecutionProtocolVersion);
    if (request->protocol_version() != protocol::kExecutionProtocolVersion || !IsValidUuid(request->instance_id()) ||
        !net::IsValidAdvertisedEndpoint(request->endpoint()) ||
        !net::IsAdvertisedEndpointAllowed(request->endpoint(), *AllowedHosts())) {
        return;
    }
    const auto state = m_service.GetState();
    if (state != PluginServiceState::kStopping && state != PluginServiceState::kStopped) {
        response->set_registered(m_service.Touch({request->endpoint(), request->instance_id()}));
    }
}
}  // namespace dcp
