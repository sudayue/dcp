/**
 * @file PluginRegService.h
 * @brief Worker 侧 Plugin 注册与租约服务
 */

#ifndef DCP_WORKER_PLUGIN_MANAGER_PLUGIN_REG_SERVICE_H
#define DCP_WORKER_PLUGIN_MANAGER_PLUGIN_REG_SERVICE_H

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include "PluginRuntimeDirectory.h"
#include "plugin_registration.pb.h"
#include "plugins/PluginConstants.h"

namespace dcp {

struct PluginHandshakeOptions
{
    int maxAttempts = 10;
    std::chrono::milliseconds attemptTimeout{2000};
    std::chrono::milliseconds totalBudget{20000};
    std::chrono::milliseconds retryDelay{50};
};

/**
 * @class PluginRegService
 * @brief 注册成功前反向验证 Plugin Runtime，再原子写入 PluginRegistry
 */
class PluginRegService : public dcp::worker::v1::PluginRegistryService
{
public:
    /// @param leaseTtlMs 授予插件的租约 TTL（ms），默认 30s；测试可经配置调小以加速驱逐
    explicit PluginRegService(PluginRegistrationPort* registrationPort,
                              std::int64_t leaseTtlMs = kDefaultPluginLeaseTtlMs,
                              PluginHandshakeOptions handshakeOptions = {});
    /** @brief 销毁注册服务；调用方应先取消在途 Handshake */
    ~PluginRegService() override = default;

    /** @brief 禁止复制注册服务 */
    PluginRegService(const PluginRegService&) = delete;
    /** @brief 禁止复制赋值注册服务 */
    PluginRegService& operator=(const PluginRegService&) = delete;

    /** @brief 设置反连地址白名单 @param allowedHosts 精确主机、CIDR 或 DNS 后缀 */
    void SetAllowedEndpointHosts(std::vector<std::string> allowedHosts);
    /** @brief 取消正在重试或等待的注册 Handshake */
    void CancelPendingHandshakes();
    /** @brief 设置对外能力变化回调 */
    void SetAlgorithmsChangedCallback(std::function<void()> callback) { m_onAlgorithmsChanged = std::move(callback); }
    /** @brief 设置兼容描述持久化回调 */
    void SetPersistCallback(std::function<void(const std::string& routeKey, int port, const std::string& version,
                                               std::int64_t pluginId, const std::string& modelInfo,
                                               const std::vector<std::string>& algorithms, const std::string& type)>
                                callback)
    {
        m_onPersist = std::move(callback);
    }
    /** @brief 在目录失效事务完成后通知能力变化 */
    void NotifyAlgorithmsChanged()
    {
        if (m_onAlgorithmsChanged) {
            m_onAlgorithmsChanged();
        }
    }

    /** @brief 校验、反向握手并原子注册 Plugin */
    void RegisterPlugin(google::protobuf::RpcController* controller,
                        const dcp::worker::v1::RegisterPluginRequest* request,
                        dcp::worker::v1::RegisterPluginResponse* response, google::protobuf::Closure* done) override;

    /** @brief 续租精确 Plugin 实例 */
    void RenewLease(google::protobuf::RpcController* controller, const dcp::worker::v1::RenewLeaseRequest* request,
                    dcp::worker::v1::RenewLeaseResponse* response, google::protobuf::Closure* done) override;

    /** @brief 注销精确 Plugin 实例并触发统一失效事务 */
    void UnregisterPlugin(google::protobuf::RpcController* controller,
                          const dcp::worker::v1::UnregisterPluginRequest* request,
                          dcp::worker::v1::UnregisterPluginResponse* response,
                          google::protobuf::Closure* done) override;

private:
    /** @brief 在总预算内反向验证 Plugin 身份 */
    bool VerifyPlugin(const dcp::worker::v1::RegisterPluginRequest& request);
    /** @brief 在不发起连接前校验反连 endpoint 策略 */
    bool IsEndpointAllowed(const std::string& endpoint) const;
    /** @brief 从 endpoint 提取端口 @return 非法时返回 -1 */
    static int ExtractPort(const std::string& endpoint);

    PluginRegistrationPort* m_registrationPort = nullptr;  ///< 借用 WorkerComponent 持有的目录写入端口
    std::int64_t m_leaseTtlMs;                             ///< 授予插件的租约 TTL（ms），由 Worker 配置注入
    PluginHandshakeOptions m_handshakeOptions;
    std::atomic<bool> m_handshakeStopping{false};
    std::mutex m_handshakeWaitMutex;
    std::condition_variable m_handshakeWaitCondition;
    std::function<void()> m_onAlgorithmsChanged;
    std::function<void(const std::string&, int, const std::string&, std::int64_t, const std::string&,
                       const std::vector<std::string>&, const std::string&)>
        m_onPersist;
    std::vector<std::string> m_allowedEndpointHosts;
};

}  // namespace dcp

#endif  // DCP_WORKER_PLUGIN_MANAGER_PLUGIN_REG_SERVICE_H
