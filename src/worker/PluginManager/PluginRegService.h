/**
 * @file PluginRegService.h
 * @brief Worker 侧插件注册服务 — 接收插件容器的 RegisterModel RPC
 *
 * 实现 ModelRegistryService（plugin_registry.proto），
 * 插件容器启动后调用此服务注册自己。
 *
 * catalog id 匹配在 model_manager 侧：
 * model_manager 启动时本地匹配 catalog id，通过 RegisterModelRequest.id 上报，
 * 本服务直接使用请求中的 id。
 */

#ifndef DCP_WORKER_PLUGIN_MANAGER_PLUGIN_REG_SERVICE_H
#define DCP_WORKER_PLUGIN_MANAGER_PLUGIN_REG_SERVICE_H

#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "plugin_registry.pb.h"

namespace dcp {

class PluginRegistry;

/**
 * @class PluginRegService
 * @brief 接收插件注册的 brpc 服务
 *
 * 实现 dcp.standalone.v1.ModelRegistryService。
 * 收到注册请求后反连插件做 Handshake 验证，通过后写入 PluginRegistry（路由）。
 * catalog id 直接取自 request->id()，由 PluginHost 侧匹配。
 *
 * 插件注册/注销成功后触发 m_onAlgorithmsChanged 回调，由 WorkerApp 聚合
 * PluginRegistry 中的 function 列表上报 Master（UpdateWorkerAlgorithms）。
 */
class PluginRegService : public dcp::worker::v1::ModelRegistryService
{
public:
    explicit PluginRegService(PluginRegistry* registry);
    ~PluginRegService() override = default;

    PluginRegService(const PluginRegService&) = delete;
    PluginRegService& operator=(const PluginRegService&) = delete;

    /**
     * @brief 配置允许反连的插件主机
     * @param allowedHosts 精确主机或以点开头的 DNS 后缀；空列表仅允许回环地址
     */
    void SetAllowedEndpointHosts(std::vector<std::string> allowedHosts);

    /** @brief 配置插件注册共享密钥；空值表示兼容期不强制鉴权 */
    void SetRegistrationSecret(std::string secret);

    /**
     * @brief 设置算法变更回调
     *
     * 每次 RegisterModel/UnregisterModel 成功后调用一次，回调内由 WorkerApp
     * 聚合 PluginRegistry::ListAll() 的 functions 上报 Master。
     */
    void SetAlgorithmsChangedCallback(std::function<void()> callback) { m_onAlgorithmsChanged = std::move(callback); }

    /// 设置插件持久化回调（RegisterModel 成功时调用，传入完整注册数据）
    void SetPersistCallback(std::function<void(const std::string& pluginId, int port, const std::string& version,
                                               int catalogId, const std::string& modelInfo,
                                               const std::vector<std::string>& algorithms, const std::string& type)>
                                cb)
    {
        m_onPersist = std::move(cb);
    }

    /// 设置插件移除回调（UnregisterModel/驱逐时调用）
    void SetRemoveCallback(std::function<void(const std::string& pluginId)> cb) { m_onRemove = std::move(cb); }

    /**
     * @brief 触发一次算法变更通知
     *
     * 供 WorkerComponent 在执行期惰性清理 / 健康探测驱逐失效插件后调用，
     * 使 WorkerApp 聚合最新算法列表上报 Master（从 ListAlgorithms 移除失效算法）。
     */
    void NotifyAlgorithmsChanged()
    {
        if (m_onAlgorithmsChanged) {
            m_onAlgorithmsChanged();
        }
    }

    // ========== ModelRegistryService RPC 实现 ==========

    void RegisterModel(google::protobuf::RpcController* cntl, const dcp::worker::v1::RegisterModelRequest* request,
                       dcp::worker::v1::RegisterModelResponse* response, google::protobuf::Closure* done) override;

    void UnregisterModel(google::protobuf::RpcController* cntl, const dcp::worker::v1::UnregisterModelRequest* request,
                         dcp::worker::v1::UnregisterModelResponse* response, google::protobuf::Closure* done) override;

    void RenewModel(google::protobuf::RpcController* cntl, const dcp::worker::v1::RenewModelRequest* request,
                    dcp::worker::v1::RenewModelResponse* response, google::protobuf::Closure* done) override;

private:
    /**
     * @brief 反连插件做 Handshake 验证
     *
     * @param endpoint 插件对 Worker 发布的反连地址
     * @return true 验证通过
     */
    bool VerifyPlugin(const std::string& endpoint, const dcp::worker::v1::RegisterModelRequest& request);

    bool IsEndpointAllowed(const std::string& endpoint) const;
    bool AcceptAuthenticatedNonce(std::int64_t timestampMs, const std::string& nonce, bool signatureValid);

    PluginRegistry* m_registry;  // 非拥有
    std::function<void()> m_onAlgorithmsChanged;
    std::function<void(const std::string&, int, const std::string&, int, const std::string&,
                       const std::vector<std::string>&, const std::string&)>
        m_onPersist;
    std::function<void(const std::string&)> m_onRemove;
    std::vector<std::string> m_allowedEndpointHosts;
    std::string m_registrationSecret;
    std::mutex m_authMutex;
    std::unordered_map<std::string, std::int64_t> m_seenNonces;
};

}  // namespace dcp

#endif  // DCP_WORKER_PLUGIN_MANAGER_PLUGIN_REG_SERVICE_H
