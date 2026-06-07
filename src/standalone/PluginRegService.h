/**
 * @file PluginRegService.h
 * @brief Worker 侧插件注册服务 — 接收插件容器的 RegisterModel RPC
 *
 * 实现 ModelRegistryService（plugin_registry.proto），
 * 插件容器启动后调用此服务注册自己。
 */

#ifndef DCP_STANDALONE_PLUGIN_REG_SERVICE_H
#define DCP_STANDALONE_PLUGIN_REG_SERVICE_H

#include <memory>

#include "plugin/BenchmarkCatalog.h"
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
 * PluginMetaStore（元数据）。
 */
class PluginRegService : public dcp::standalone::v1::ModelRegistryService {
public:
    explicit PluginRegService(ModelRegistry* registry, PluginMetaStore* metaStore = nullptr);
    ~PluginRegService() override = default;

    PluginRegService(const PluginRegService&) = delete;
    PluginRegService& operator=(const PluginRegService&) = delete;

    /** @brief 设置基准评测目录（用于 PluginHost 注册时匹配 catalog id） */
    void SetBenchmarkCatalogs(const std::vector<BenchmarkCatalog>* catalogs);

    // ========== ModelRegistryService RPC 实现 ==========

    void RegisterModel(google::protobuf::RpcController* cntl,
                       const dcp::standalone::v1::RegisterModelRequest* request,
                       dcp::standalone::v1::RegisterModelResponse* response,
                       google::protobuf::Closure* done) override;

    void UnregisterModel(google::protobuf::RpcController* cntl,
                         const dcp::standalone::v1::UnregisterModelRequest* request,
                         dcp::standalone::v1::UnregisterModelResponse* response,
                         google::protobuf::Closure* done) override;

private:
    /**
     * @brief 反连插件做 Handshake 验证
     *
     * @param port 插件监听端口
     * @return true 验证通过
     */
    bool VerifyPlugin(int port, const dcp::standalone::v1::RegisterModelRequest& request);

    /**
     * @brief 用 catalog 匹配并返回对应的 id
     *
     * 遍历所有 catalog 的 models[]，与 model_info.json 做 6 字段匹配。
     *
     * @param modelInfoJson model_info.json 原文
     * @return 匹配到的 catalog id，无匹配时 -1
     */
    int MatchCatalogId(const std::string& modelInfoJson) const;

    ModelRegistry* m_registry;    // 非拥有
    PluginMetaStore* m_metaStore; // 非拥有，可选
    const std::vector<BenchmarkCatalog>* m_catalogs = nullptr; // 非拥有
};

}  // namespace dcp

#endif  // DCP_STANDALONE_PLUGIN_REG_SERVICE_H
