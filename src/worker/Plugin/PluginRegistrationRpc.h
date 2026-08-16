/**
 * @file PluginRegistrationRpc.h
 * @brief Worker Plugin 注册 RPC Adapter
 */

#ifndef DCP_WORKER_PLUGIN_PLUGIN_REGISTRATION_RPC_H
#define DCP_WORKER_PLUGIN_PLUGIN_REGISTRATION_RPC_H

#include <string>
#include <vector>

#include "Plugin/PluginService.h"
#include "plugin_registration.pb.h"

namespace dcp {

/** @brief 校验 Plugin 对外 endpoint 的固定地址格式 */
bool IsValidPluginEndpoint(const std::string& endpoint);

/** @brief 按 Worker 配置的主机白名单校验 Plugin endpoint */
bool IsPluginEndpointAllowed(const std::string& endpoint, const std::vector<std::string>& allowedHosts);

/**
 * @brief Proto ↔ PluginService 适配器
 *
 * 只负责：Proto 非空和基础格式校验、endpoint allowlist、
 * Proto → RegisterPluginCommand、调用 PluginService、结果 → Proto
 */
class PluginRegistrationRpc : public dcp::worker::v1::PluginRegistryService
{
public:
    explicit PluginRegistrationRpc(PluginService& pluginService);

    void SetAllowedEndpointHosts(std::vector<std::string> allowedHosts);

    void RegisterPlugin(google::protobuf::RpcController* controller,
                        const dcp::worker::v1::RegisterPluginRequest* request,
                        dcp::worker::v1::RegisterPluginResponse* response, google::protobuf::Closure* done) override;

private:
    bool IsEndpointAllowed(const std::string& endpoint) const;
    std::optional<worker::RegisterPluginCommand> BuildCommand(const dcp::worker::v1::RegisterPluginRequest& request,
                                                              std::string* error) const;

    PluginService& m_pluginService;
    std::vector<std::string> m_allowedEndpointHosts;
};

}  // namespace dcp

#endif  // DCP_WORKER_PLUGIN_PLUGIN_REGISTRATION_RPC_H
