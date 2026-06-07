/**
 * @file WorkerComponent.h
 * @brief Worker 组件 — 整合模型路由 + 插件注册 + 执行调度
 *
 * StandaloneApp 内部的 Worker 角色，组合：
 *   - ModelRegistry（model_id → port 路由表）
 *   - PluginRegService（接收插件注册 RPC）
 *   - PluginChannelPool（brpc Channel 缓存）
 *   - Execute（执行入口）
 */

#ifndef DCP_STANDALONE_WORKER_COMPONENT_H
#define DCP_STANDALONE_WORKER_COMPONENT_H

#include <bthread/mutex.h>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include <brpc/channel.h>

#include "ModelRegistry.h"
#include "plugin/BenchmarkCatalog.h"
#include "plugin/PluginMetaStore.h"
#include "plugin_runtime.pb.h"

namespace dcp {

class ModelRegistry;
class PluginRegService;

/**
 * @class WorkerComponent
 * @brief Standalone 模式下的 Worker 组件
 *
 * 负责插件生命周期管理和执行路由：
 *   1. 启动 PluginRegService 接收插件注册
 *   2. 维护 ModelRegistry（model_id → port）
 *   3. 管理 brpc Channel 池（port → Channel + Stub）
 *   4. 提供 Execute() 入口给 Master 调用
 */
class WorkerComponent {
public:
    WorkerComponent();
    ~WorkerComponent();

    WorkerComponent(const WorkerComponent&) = delete;
    WorkerComponent& operator=(const WorkerComponent&) = delete;

    // ========== 查询 ==========

    /** @brief 检查 model_id 是否已注册 */
    bool HasModel(const std::string& pluginId) const;

    /** @brief 列出所有已注册的 model_id */
    std::vector<std::string> ListModels() const;

    /** @brief 列出所有已注册的插件元数据（含 model_info.json） */
    std::vector<PluginMeta> ListModelMetas() const;

    /** @brief 获取已注册模型数量 */
    size_t GetModelCount() const;

    /** @brief 根据 function 名查找对应的 plugin_id */
    std::optional<std::string> FindModelByFunction(const std::string& function) const;

    /** @brief 根据 catalog id 反向查找 plugin_id */
    std::optional<std::string> FindPluginIdById(int id) const;

    // ========== 执行 ==========

    /**
     * @brief 执行模型计算
     *
     * @param pluginId   目标模型 ID
     * @param function  算法功能名
     * @param payloadJson 输入载荷（JSON）
     * @param[out] response 执行结果
     * @return true RPC 传输完成（需检查 response.code），false 传输层失败
     */
    bool Execute(const std::string& pluginId, const std::string& function,
                 const std::string& payloadJson,
                 dcp::plugin::v1::PluginExecuteResponse* response);

    // ========== 插件管理服务访问 ==========

    /** @brief 获取 PluginRegService（注册到 brpc Server） */
    PluginRegService* GetRegService();

    /** @brief 获取 PluginMetaStore（供 Master 查询 ZIP 插件元数据） */
    PluginMetaStore* GetMetaStore();

    /** @brief 设置基准评测目录（传给 PluginRegService 用于匹配 catalog id） */
    void SetBenchmarkCatalogs(std::vector<BenchmarkCatalog> catalogs);

private:
    /** brpc Channel + Stub 缓存 */
    struct ChannelEntry {
        brpc::Channel channel;
        std::unique_ptr<dcp::plugin::v1::PluginRuntimeService_Stub> stub;
    };

    /** 获取或创建到指定端口的 Channel */
    std::shared_ptr<ChannelEntry> GetOrCreateChannel(int port);

    std::unique_ptr<ModelRegistry> m_registry;
    std::unique_ptr<PluginMetaStore> m_metaStore;
    std::unique_ptr<PluginRegService> m_regService;
    std::vector<BenchmarkCatalog> m_benchmarkCatalogs;

    mutable bthread::Mutex m_channelMutex;
    std::unordered_map<int, std::shared_ptr<ChannelEntry>> m_channels;
};

}  // namespace dcp

#endif  // DCP_STANDALONE_WORKER_COMPONENT_H
