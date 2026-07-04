/**
 * @file ModelRegistry.h
 * @brief Worker 侧模型路由表 — model_id → port 映射
 *
 * 纯数据结构，维护已注册模型的端口映射和 function→model_id 索引。
 * 线程安全（bthread::Mutex），无 brpc 依赖。
 */

#ifndef DCP_PLUGIN_WORKER_RUNTIME_MODEL_REGISTRY_H
#define DCP_PLUGIN_WORKER_RUNTIME_MODEL_REGISTRY_H

#include <bthread/mutex.h>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace dcp {

/**
 * @brief 已注册模型的路由信息
 */
struct ModelRoute {
    std::string pluginId;
    int port = 0;
    std::vector<std::string> functions;
};

/**
 * @class ModelRegistry
 * @brief Worker 侧模型注册表
 *
 * 管理所有已注册模型的 model_id → port 映射。
 * 插件容器启动后通过 RegisterModel RPC 注册到此表。
 */
class ModelRegistry {
public:
    ModelRegistry() = default;
    ~ModelRegistry() = default;

    ModelRegistry(const ModelRegistry&) = delete;
    ModelRegistry& operator=(const ModelRegistry&) = delete;

    /**
     * @brief 注册模型
     *
     * 同 pluginId 重复注册时区分语义：
     * - 同 port：幂等重复注册（插件未崩溃，仅重连），直接返回 true。
     * - 不同 port：视为插件崩溃后重启换端口，先清旧 function 索引再覆盖 port/functions，
     *   返回 true（崩溃恢复，避免陈旧路由阻塞重注册）。
     *
     * @param pluginId   SHA256(model_info.json) 前 12 位
     * @param port      插件 brpc 监听端口
     * @param functions model_info.json 中的 function 列表
     * @return true 注册成功（含幂等/崩溃恢复覆盖）
     */
    bool Register(const std::string& pluginId, int port,
                  const std::vector<std::string>& functions);

    /**
     * @brief 注销模型
     * @return true 找到并移除，false 未找到
     */
    bool Unregister(const std::string& pluginId);

    /**
     * @brief 根据 model_id 查找端口
     */
    std::optional<int> FindPort(const std::string& pluginId) const;

    /**
     * @brief 根据 function 名查找对应的 model_id
     */
    std::optional<std::string> FindModelByFunction(const std::string& function) const;

    /**
     * @brief 获取所有已注册模型的路由信息
     */
    std::vector<ModelRoute> ListAll() const;

    /**
     * @brief 已注册模型数量
     */
    size_t Count() const;

    /**
     * @brief 清空所有注册信息
     */
    void Clear();

private:
    mutable bthread::Mutex m_mutex;
    std::unordered_map<std::string, ModelRoute> m_routes;
    std::unordered_map<std::string, std::string> m_funcToModel;
};

}  // namespace dcp

#endif  // DCP_PLUGIN_WORKER_RUNTIME_MODEL_REGISTRY_H
