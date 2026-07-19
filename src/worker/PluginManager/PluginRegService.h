/**
 * @file PluginRegService.h
 * @brief Worker 侧 Plugin 注册与租约服务
 */

#ifndef DCP_WORKER_PLUGIN_MANAGER_PLUGIN_REG_SERVICE_H
#define DCP_WORKER_PLUGIN_MANAGER_PLUGIN_REG_SERVICE_H

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "plugin_registration.pb.h"
#include "plugins/PluginConstants.h"

namespace dcp {

class PluginRegistry;

/**
 * @class PluginRegService
 * @brief 注册成功前反向验证 Plugin Runtime，再原子写入 PluginRegistry
 */
class PluginRegService : public dcp::worker::v1::PluginRegistryService
{
public:
    /// @param leaseTtlMs 授予插件的租约 TTL（ms），默认 30s；测试可经配置调小以加速驱逐
    explicit PluginRegService(PluginRegistry* registry, std::int64_t leaseTtlMs = kDefaultPluginLeaseTtlMs);
    ~PluginRegService() override = default;

    PluginRegService(const PluginRegService&) = delete;
    PluginRegService& operator=(const PluginRegService&) = delete;

    void SetAllowedEndpointHosts(std::vector<std::string> allowedHosts);
    void SetAlgorithmsChangedCallback(std::function<void()> callback) { m_onAlgorithmsChanged = std::move(callback); }
    void SetPersistCallback(std::function<void(const std::string& pluginId, int port, const std::string& version,
                                               int catalogId, const std::string& modelInfo,
                                               const std::vector<std::string>& algorithms, const std::string& type)>
                                callback)
    {
        m_onPersist = std::move(callback);
    }
    void SetRemoveCallback(std::function<void(const std::string& pluginId)> callback)
    {
        m_onRemove = std::move(callback);
    }

    void NotifyAlgorithmsChanged()
    {
        if (m_onAlgorithmsChanged) {
            m_onAlgorithmsChanged();
        }
    }

    void RegisterPlugin(google::protobuf::RpcController* controller,
                        const dcp::worker::v1::RegisterPluginRequest* request,
                        dcp::worker::v1::RegisterPluginResponse* response, google::protobuf::Closure* done) override;

    void RenewLease(google::protobuf::RpcController* controller, const dcp::worker::v1::RenewLeaseRequest* request,
                    dcp::worker::v1::RenewLeaseResponse* response, google::protobuf::Closure* done) override;

    void UnregisterPlugin(google::protobuf::RpcController* controller,
                          const dcp::worker::v1::UnregisterPluginRequest* request,
                          dcp::worker::v1::UnregisterPluginResponse* response,
                          google::protobuf::Closure* done) override;

private:
    bool VerifyPlugin(const dcp::worker::v1::RegisterPluginRequest& request);
    bool IsEndpointAllowed(const std::string& endpoint) const;
    static int ExtractPort(const std::string& endpoint);

    PluginRegistry* m_registry = nullptr;  ///< 借用 WorkerComponent 持有的注册表，不参与所有权
    std::int64_t m_leaseTtlMs;             ///< 授予插件的租约 TTL（ms），由 Worker 配置注入
    std::function<void()> m_onAlgorithmsChanged;
    std::function<void(const std::string&, int, const std::string&, int, const std::string&,
                       const std::vector<std::string>&, const std::string&)>
        m_onPersist;
    std::function<void(const std::string&)> m_onRemove;
    std::vector<std::string> m_allowedEndpointHosts;
};

}  // namespace dcp

#endif  // DCP_WORKER_PLUGIN_MANAGER_PLUGIN_REG_SERVICE_H
