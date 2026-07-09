/**
 * @file PluginRegistry.h
 * @brief Worker 侧插件路由表 — plugin_id → port 映射
 *
 * 纯数据结构，维护已注册插件的端口映射和 function→plugin_id 索引。
 * 线程安全（bthread::Mutex），无 brpc 依赖。
 */

#ifndef DCP_WORKER_PLUGIN_MANAGER_PLUGIN_REGISTRY_H
#define DCP_WORKER_PLUGIN_MANAGER_PLUGIN_REGISTRY_H

#include <bthread/mutex.h>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace dcp {

/**
 * @brief 已注册插件的路由信息
 */
struct PluginRoute {
    std::string pluginId;
    int port = 0;
    int catalogId = -1;               ///< catalog JSON models[].id（ZIP 插件专属；源码构建插件上报 -1，不建 id 索引）
    std::vector<std::string> functions;
};

/**
 * @class PluginRegistry
 * @brief Worker 侧插件注册表
 *
 * 管理所有已注册插件的 plugin_id → port 映射。
 * 插件容器启动后通过 RegisterModel RPC 注册到此表。
 */
class PluginRegistry {
public:
    PluginRegistry() = default;
    ~PluginRegistry() = default;

    PluginRegistry(const PluginRegistry&) = delete;
    PluginRegistry& operator=(const PluginRegistry&) = delete;

    /**
     * @brief 注册插件
     *
     * 同 pluginId 重复注册时区分语义：
     * - 同 port：幂等重复注册（插件未崩溃，仅重连），直接返回 true。
     * - 不同 port：视为插件崩溃后重启换端口，先清旧 function 索引再覆盖 port/functions，
     *   返回 true（崩溃恢复，避免陈旧路由阻塞重注册）。
     *
     * @param pluginId   SHA256(model_info.json) 前 12 位
     * @param port      插件 brpc 监听端口
     * @param catalogId catalog JSON models[].id（无 catalog 传 -1，不建 id 索引）
     * @param functions model_info.json 中的 function 列表
     * @return true 注册成功（含幂等/崩溃恢复覆盖）
     */
    bool Register(const std::string& pluginId, int port, int catalogId,
                  const std::vector<std::string>& functions);

    /**
     * @brief 注销插件
     * @return true 找到并移除，false 未找到
     */
    bool Unregister(const std::string& pluginId);

    /**
     * @brief 根据 plugin_id 查找端口
     */
    std::optional<int> FindPort(const std::string& pluginId) const;

    /**
     * @brief 根据 function 名查找对应的 plugin_id
     */
    std::optional<std::string> FindPluginByFunction(const std::string& function) const;

    /**
     * @brief 根据 catalog id 查找对应的 plugin_id
     *
     * 仅 catalogId >= 0 的注册会建立索引；未匹配返回 nullopt。
     */
    std::optional<std::string> FindPluginById(int id) const;

    /**
     * @brief 获取所有已注册插件的路由信息
     */
    std::vector<PluginRoute> ListAll() const;

    /**
     * @brief 已注册插件数量
     */
    size_t Count() const;

    /**
     * @brief 清空所有注册信息
     */
    void Clear();

private:
    mutable bthread::Mutex m_mutex;
    std::unordered_map<std::string, PluginRoute> m_routes;
    std::unordered_map<std::string, std::string> m_funcToPlugin;
    std::unordered_map<int, std::string> m_idToPlugin;
};

}  // namespace dcp

#endif  // DCP_WORKER_PLUGIN_MANAGER_PLUGIN_REGISTRY_H
