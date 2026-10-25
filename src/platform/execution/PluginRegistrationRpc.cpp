
#include "PluginRegistrationRpc.h"

#include <exception>
#include <mutex>
#include <utility>

#include <brpc/closure_guard.h>
#include <bthread/mutex.h>

#include "dcp/ProtocolVersion.h"
#include "infra/identity/Uuid.h"
#include "infra/log/Log.h"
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

std::optional<PluginInstanceAdvertisement> PluginRegistrationRpc::Decode(
    const dcp::common::PluginInstanceAdvertisement& request, std::string& error
) const
{
    auto instance = protocol::ReadInstanceAdvertisement(request, error);
    if (!instance) {
        return std::nullopt;
    }
    if (!net::IsAdvertisedEndpointAllowed(instance->rpcEndpoint, *AllowedHosts())) {
        error = "插件实例端点未在允许范围内";
        return std::nullopt;
    }
    return instance;
}

void PluginRegistrationRpc::BeginPluginRegistration(
    google::protobuf::RpcController*, const dcp::common::BeginPluginRegistrationRequest* request,
    dcp::common::BeginPluginRegistrationResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);
    response->set_success(false);
    response->clear_session_id();
    response->set_protocol_version(protocol::kRpcVersion);
    if (request->protocol_version() != protocol::kRpcVersion) {
        response->set_message("插件 RPC 协议版本不匹配");
        return;
    }
    try {
        const auto state = m_service.GetState();
        if (state == PluginServiceState::kStopping || state == PluginServiceState::kStopped) {
            response->set_message("Worker 插件目录正在停止");
            return;
        }
        if (!IsValidUuid(request->instance_id()) || !IsValidUuid(request->attempt_id()) ||
            !net::IsValidAdvertisedEndpoint(request->endpoint()) ||
            !net::IsAdvertisedEndpointAllowed(request->endpoint(), *AllowedHosts())) {
            response->set_message("登记申请的实例、尝试标识或端点无效");
            return;
        }
        auto result = m_service.BeginRegistration({request->instance_id(), request->endpoint(), request->attempt_id()});
        response->set_success(result.success);
        response->set_message(result.message.substr(0, protocol::kMaxMessageBytes));
        if (result.success) {
            response->set_session_id(std::move(result.sessionId));
        }
    } catch (const std::exception& error) {
        response->set_message(std::string("申请插件登记异常：") + error.what());
    } catch (...) {
        response->set_message("申请插件登记发生未知异常");
    }
}

void PluginRegistrationRpc::RegisterPlugin(
    google::protobuf::RpcController*, const dcp::common::RegisterPluginRequest* request,
    dcp::common::RegisterPluginResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);

    response->set_success(false);
    response->set_protocol_version(protocol::kRpcVersion);
    if (request->protocol_version() != protocol::kRpcVersion) {
        response->set_message("插件 RPC 协议版本不匹配");
        return;
    }
    try {
        const auto state = m_service.GetState();
        if (state == PluginServiceState::kStopping || state == PluginServiceState::kStopped) {
            response->set_message("Worker 插件目录正在停止");
            return;
        }
        if (!IsValidUuid(request->session_id())) {
            response->set_message("登记会话票据无效");
            return;
        }
        std::string error;
        auto command = Decode(request->instance(), error);
        if (!command) {
            response->set_message(error);
            return;
        }
        const auto result = m_service.RegisterPlugin(request->session_id(), std::move(*command));
        response->set_success(result.IsSuccess());
        response->set_message(result.message.substr(0, protocol::kMaxMessageBytes));
    } catch (const std::exception& error) {
        response->set_message(std::string("插件登记异常：") + error.what());
    } catch (...) {
        response->set_message("插件登记发生未知异常");
    }
}

void PluginRegistrationRpc::PluginHeartbeat(
    google::protobuf::RpcController*, const dcp::common::PluginHeartbeatRequest* request,
    dcp::common::PluginHeartbeatResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);
    response->set_registered(false);

    if (!IsValidUuid(request->instance_id()) || !IsValidUuid(request->session_id()) ||
        !net::IsValidAdvertisedEndpoint(request->endpoint()) ||
        !net::IsAdvertisedEndpointAllowed(request->endpoint(), *AllowedHosts())) {
        return;
    }
    const auto state = m_service.GetState();
    if (state != PluginServiceState::kStopping && state != PluginServiceState::kStopped) {
        response->set_registered(m_service.Touch({request->endpoint(), request->instance_id(), request->session_id()}));
    }
}
void PluginRegistrationRpc::ClosePluginRegistration(
    google::protobuf::RpcController*, const dcp::common::ClosePluginRegistrationRequest* request,
    dcp::common::ClosePluginRegistrationResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);
    response->set_closed(false);
    if (!IsValidUuid(request->instance_id()) || !IsValidUuid(request->session_id()) ||
        !net::IsValidAdvertisedEndpoint(request->endpoint()) ||
        !net::IsAdvertisedEndpointAllowed(request->endpoint(), *AllowedHosts())) {
        return;
    }
    try {
        const auto state = m_service.GetState();
        if (state != PluginServiceState::kStopping && state != PluginServiceState::kStopped) {
            response->set_closed(
                m_service.CloseRegistration({request->endpoint(), request->instance_id(), request->session_id()})
            );
        }
    } catch (const std::exception& error) {
        ERRLOG("注销插件登记异常：%s", error.what());
    } catch (...) {
        ERRLOG("注销插件登记发生未知异常");
    }
}
}  // namespace dcp
