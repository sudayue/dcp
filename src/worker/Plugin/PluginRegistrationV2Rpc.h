/**
 * @file PluginRegistrationV2Rpc.h
 * @brief Worker Plugin v2 注册与心跳 RPC Adapter
 */

#ifndef DCP_WORKER_PLUGIN_PLUGIN_REGISTRATION_V2_RPC_H
#define DCP_WORKER_PLUGIN_PLUGIN_REGISTRATION_V2_RPC_H

#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "Plugin/PluginClient.h"
#include "Plugin/PluginService.h"
#include "plugin_registration_v2.pb.h"

namespace dcp {

/**
 * @brief 串行执行 Probe 与目录替换，保证后完成的旧注册不能覆盖新 runtime
 */
class PluginRegistrationV2Rpc : public dcp::worker::v2::PluginRegistrationService
{
public:
    using ProbeFunction = std::function<PluginProbeResult(const std::string&)>;

    PluginRegistrationV2Rpc(PluginService& pluginService, ProbeFunction probe);

    void SetAllowedEndpointHosts(std::vector<std::string> allowedHosts);

    void RegisterPlugin(google::protobuf::RpcController* controller,
                        const dcp::worker::v2::RegisterPluginRequest* request,
                        dcp::worker::v2::RegisterPluginResponse* response, google::protobuf::Closure* done) override;

    void PluginHeartbeat(google::protobuf::RpcController* controller,
                         const dcp::worker::v2::PluginHeartbeatRequest* request,
                         dcp::worker::v2::PluginHeartbeatResponse* response, google::protobuf::Closure* done) override;

private:
    std::optional<worker::RegisterPluginCommand> ValidateAndBuild(const dcp::worker::v2::RegisterPluginRequest& request,
                                                                  std::string* error) const;

    PluginService& m_pluginService;
    ProbeFunction m_probe;
    std::vector<std::string> m_allowedEndpointHosts;
};

}  // namespace dcp

#endif  // DCP_WORKER_PLUGIN_PLUGIN_REGISTRATION_V2_RPC_H
