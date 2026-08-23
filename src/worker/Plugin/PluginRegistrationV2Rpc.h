/**
 * @file PluginRegistrationV2Rpc.h
 * @brief Worker Plugin v2 注册与心跳 RPC Adapter
 */

#ifndef DCP_WORKER_PLUGIN_PLUGIN_REGISTRATION_V2_RPC_H
#define DCP_WORKER_PLUGIN_PLUGIN_REGISTRATION_V2_RPC_H

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include <bthread/mutex.h>

#include "Plugin/PluginClient.h"
#include "Plugin/PluginService.h"
#include "plugin_registration_v2.pb.h"

namespace dcp {

/**
 * @brief 使用 per-endpoint ticket 线性化注册，Probe 锁外执行，旧注册不得覆盖新 runtime
 */
class PluginRegistrationV2Rpc : public dcp::worker::v2::PluginRegistrationService
{
public:
    using ProbeFunction = std::function<PluginProbeResult(const std::string&)>;
    using RegistrationTicket = std::uint64_t;

    PluginRegistrationV2Rpc(PluginService& pluginService, ProbeFunction probe);

    /**
     * @brief 设置允许的插件发布 endpoint 主机白名单
     *
     * 内部为快照原子替换：可在 RPC 服务运行前一次性配置，
     * 运行中重复调用亦安全（读侧经锁获取快照，无数据竞争）。
     */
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
    std::shared_ptr<const std::vector<std::string>> AllowedEndpointHostsSnapshot() const;

    PluginService& m_pluginService;
    ProbeFunction m_probe;
    /// 只读快照：写侧整体替换、读侧经 m_hostsMutex 获取后无锁使用
    std::shared_ptr<const std::vector<std::string>> m_allowedEndpointHosts;
    mutable bthread::Mutex m_hostsMutex;

    // C09.1-02：每个注册请求在锁内颁发 ticket，Probe 放锁外执行，提交前校验 ticket 仍是最新
    bthread::Mutex m_registrationMutex;
    RegistrationTicket m_registrationSeq = 0;
    std::unordered_map<std::string, RegistrationTicket> m_latestTicket;
};

}  // namespace dcp

#endif  // DCP_WORKER_PLUGIN_PLUGIN_REGISTRATION_V2_RPC_H
