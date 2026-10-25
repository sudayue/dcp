/** @file PluginRegistrationRpc.h
 * @brief 插件主动登记、端点准入和实例续租的 RPC 边界。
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
class PluginRegistrationRpc final : public dcp::node::PluginRegistrationService
{
public:
    explicit PluginRegistrationRpc(PluginService& service);
    ~PluginRegistrationRpc() override;
    /** @brief 发布允许反连的主机快照；空表允许全部已校验固定端点。 */
    void SetAllowedEndpointHosts(std::vector<std::string> allowedHosts);
    /** @brief 申请有期限的待提交会话；仅成功提交完整声明后才发布路由。 */
    void BeginPluginRegistration(
        google::protobuf::RpcController* controller, const dcp::common::BeginPluginRegistrationRequest* request,
        dcp::common::BeginPluginRegistrationResponse* response, google::protobuf::Closure* done
    ) override;
    /** @brief 校验接入版本和会话后提交冻结声明；重复提交不续租。 */
    void RegisterPlugin(
        google::protobuf::RpcController* controller, const dcp::common::RegisterPluginRequest* request,
        dcp::common::RegisterPluginResponse* response, google::protobuf::Closure* done
    ) override;
    void PluginHeartbeat(
        google::protobuf::RpcController* controller, const dcp::common::PluginHeartbeatRequest* request,
        dcp::common::PluginHeartbeatResponse* response, google::protobuf::Closure* done
    ) override;

    /** @brief 仅关闭准确的当前会话；旧请求不能撤销新登记。 */
    void ClosePluginRegistration(
        google::protobuf::RpcController* controller, const dcp::common::ClosePluginRegistrationRequest* request,
        dcp::common::ClosePluginRegistrationResponse* response, google::protobuf::Closure* done
    ) override;

private:
    struct EndpointPolicy;
    std::shared_ptr<const std::vector<std::string>> AllowedHosts() const;
    std::optional<PluginInstanceAdvertisement> Decode(
        const dcp::common::PluginInstanceAdvertisement& request, std::string& error
    ) const;
    PluginService& m_service;
    std::unique_ptr<EndpointPolicy> m_endpointPolicy;
};
}  // namespace dcp

#endif  // DCP_PLATFORM_EXECUTION_PLUGIN_REGISTRATION_RPC_H
