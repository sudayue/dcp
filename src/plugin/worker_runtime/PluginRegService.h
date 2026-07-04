/**
 * @file PluginRegService.h
 * @brief Worker 侧插件注册服务 — 接收插件容器的 RegisterModel RPC
 *
 * 实现 ModelRegistryService（plugin_registry.proto），
 * 插件容器启动后调用此服务注册自己。
 *
 * catalog id 匹配已下沉到 PluginHost 侧：
 * PluginHost 启动时本地匹配 catalog id，通过 RegisterModelRequest.id 上报，
 * 本服务直接使用请求中的 id，不再需要 BenchmarkCatalog。
 */

#ifndef DCP_PLUGIN_WORKER_RUNTIME_PLUGIN_REG_SERVICE_H
#define DCP_PLUGIN_WORKER_RUNTIME_PLUGIN_REG_SERVICE_H

#include <functional>
#include <memory>

#include "plugin_registry.pb.h"

namespace dcp {

class ModelRegistry;
class PluginMetaStore;

/**
 * @class PluginRegService
 * @brief 接收插件注册的 brpc 服务
 *
 * 实现 dcp.standalone.v1.ModelRegistryService。
 * 收到注册请求后反连插件做 Handshake 验证，通过后分别写入 ModelRegistry（路由）和
 * PluginMetaStore（元数据）。catalog id 直接取自 request->id()，由 PluginHost 侧匹配。
 *
 * 插件注册/注销成功后触发 m_onAlgorithmsChanged 回调，由 WorkerApp 聚合
 * ModelRegistry 中的 function 列表上报 Master（UpdateWorkerAlgorithms）。
 */
class PluginRegService : public dcp::worker::v1::ModelRegistryService {
public:
    explicit PluginRegService(ModelRegistry* registry, PluginMetaStore* metaStore = nullptr);
    ~PluginRegService() override = default;

    PluginRegService(const PluginRegService&) = delete;
    PluginRegService& operator=(const PluginRegService&) = delete;

    /**
     * @brief 设置算法变更回调
     *
     * 每次 RegisterModel/UnregisterModel 成功后调用一次，回调内由 WorkerApp
     * 聚合 ModelRegistry::ListAll() 的 functions 上报 Master。
     */
    void SetAlgorithmsChangedCallback(std::function<void()> callback) {
        m_onAlgorithmsChanged = std::move(callback);
    }

    /**
     * @brief 触发一次算法变更通知
     *
     * 供 WorkerComponent 在执行期惰性清理 / 健康探测驱逐失效插件后调用，
     * 使 WorkerApp 聚合最新算法列表上报 Master（从 ListAlgorithms 移除失效算法）。
     */
    void NotifyAlgorithmsChanged() {
        if (m_onAlgorithmsChanged) {
            m_onAlgorithmsChanged();
        }
    }

    // ========== ModelRegistryService RPC 实现 ==========

    void RegisterModel(google::protobuf::RpcController* cntl,
                       const dcp::worker::v1::RegisterModelRequest* request,
                       dcp::worker::v1::RegisterModelResponse* response,
                       google::protobuf::Closure* done) override;

    void UnregisterModel(google::protobuf::RpcController* cntl,
                         const dcp::worker::v1::UnregisterModelRequest* request,
                         dcp::worker::v1::UnregisterModelResponse* response,
                         google::protobuf::Closure* done) override;

private:
    /**
     * @brief 反连插件做 Handshake 验证
     *
     * @param port 插件监听端口
     * @return true 验证通过
     */
    bool VerifyPlugin(int port, const dcp::worker::v1::RegisterModelRequest& request);

    ModelRegistry* m_registry;    // 非拥有
    PluginMetaStore* m_metaStore; // 非拥有，可选
    std::function<void()> m_onAlgorithmsChanged;  // 算法变更通知（WorkerApp 装配）
};

}  // namespace dcp

#endif  // DCP_PLUGIN_WORKER_RUNTIME_PLUGIN_REG_SERVICE_H
