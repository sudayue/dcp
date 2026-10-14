/** @file PluginRegistrationRpc.h
 * @brief v10 插件登记、反向探测和实例续租的 RPC 边界。
 */
#ifndef DCP_PLATFORM_EXECUTION_PLUGIN_REGISTRATION_RPC_H
#define DCP_PLATFORM_EXECUTION_PLUGIN_REGISTRATION_RPC_H

#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "PluginService.h"
#include "PluginTypes.h"
#include "plugin_registration_service.pb.h"

namespace dcp {
class PluginRegistrationRpc final : public node::v10::PluginRegistrationService
{
public:
    explicit PluginRegistrationRpc(PluginService& service);
    ~PluginRegistrationRpc() override;
    /** @brief 发布允许反连的主机快照；空表允许全部已校验固定端点。 */
    void SetAllowedEndpointHosts(std::vector<std::string> allowedHosts);
    void RegisterPlugin(
        google::protobuf::RpcController* controller, const common::v10::PluginInstanceAdvertisement* request,
        common::v10::RegisterPluginResponse* response, google::protobuf::Closure* done
    ) override;
    void PluginHeartbeat(
        google::protobuf::RpcController* controller, const common::v10::PluginHeartbeatRequest* request,
        common::v10::PluginHeartbeatResponse* response, google::protobuf::Closure* done
    ) override;

private:
    struct EndpointPolicy;
    std::shared_ptr<const std::vector<std::string>> AllowedHosts() const;
    std::optional<node_execution::RegisterPluginCommand> Decode(
        const common::v10::PluginInstanceAdvertisement& request, std::string& error
    ) const;
    PluginService& m_service;
    std::unique_ptr<EndpointPolicy> m_endpointPolicy;
};
}  // namespace dcp

#endif  // DCP_PLATFORM_EXECUTION_PLUGIN_REGISTRATION_RPC_H
