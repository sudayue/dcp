/** @file PluginRegistrationRpc.h
 * @brief v3 插件登记、反向探测和实例续租的 RPC 边界。
 */
#ifndef DCP_PLATFORM_RPC_PLUGIN__PLUGIN_REGISTRATION_RPC_H
#define DCP_PLATFORM_RPC_PLUGIN__PLUGIN_REGISTRATION_RPC_H

#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "plugin_registration_v3.pb.h"
#include "runtime/execution/PluginRegistration.h"
#include "runtime/execution/PluginService.h"

namespace dcp {
class PluginRegistrationRpc final : public worker::v3::PluginRegistrationService
{
public:
    PluginRegistrationRpc(PluginService& service, PluginProbeFunction probe);
    ~PluginRegistrationRpc() override;
    /** @brief 发布允许反连的主机快照；空表允许全部已校验固定端点。 */
    void SetAllowedEndpointHosts(std::vector<std::string> allowedHosts);
    void RegisterPlugin(
        google::protobuf::RpcController* controller, const worker::v3::RegisterPluginRequest* request,
        worker::v3::RegisterPluginResponse* response, google::protobuf::Closure* done
    ) override;
    void PluginHeartbeat(
        google::protobuf::RpcController* controller, const worker::v3::PluginHeartbeatRequest* request,
        worker::v3::PluginHeartbeatResponse* response, google::protobuf::Closure* done
    ) override;

private:
    struct EndpointPolicy;
    std::shared_ptr<const std::vector<std::string>> AllowedHosts() const;
    std::optional<worker::RegisterPluginCommand> Decode(
        const worker::v3::RegisterPluginRequest& request, std::string& error
    ) const;
    PluginService& m_service;
    PluginRegistration m_registration;
    std::unique_ptr<EndpointPolicy> m_endpointPolicy;
};
}  // namespace dcp

#endif  // DCP_PLATFORM_RPC_PLUGIN__PLUGIN_REGISTRATION_RPC_H
