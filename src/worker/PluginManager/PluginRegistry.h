/*
DCP 分布式计算平台
基于 brpc 和 protobuf 构建

本程序为自由软件，遵循 GPL-3.0 许可证
*/

/**
 * @file PluginRegistry.h
 * @brief Worker 侧插件实例路由表
 */

#ifndef DCP_WORKER_PLUGIN_MANAGER_PLUGIN_REGISTRY_H
#define DCP_WORKER_PLUGIN_MANAGER_PLUGIN_REGISTRY_H

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include <bthread/mutex.h>

namespace dcp {

/**
 * @brief 插件路由的不可变实例身份
 */
struct PluginRouteIdentity
{
    std::string pluginId;
    std::string instanceId;
    std::string advertisedEndpoint;
    std::uint64_t generation = 0;
    std::string leaseToken;
};

/**
 * @brief 插件进程提交的注册声明
 */
struct PluginRegistrationClaim
{
    std::string pluginId;
    std::string instanceId;
    std::string advertisedEndpoint;
    std::string pluginVersion;
    std::string pluginType;
    std::string metadataDigest;
    std::string modelInfo;
    int port = 0;
    int catalogId = -1;
    std::vector<std::string> functions;
    bool legacy = false;
    std::chrono::milliseconds leaseTtl{30000};
};

/**
 * @brief 已注册插件实例的完整路由
 */
struct PluginRoute
{
    std::string pluginId;
    std::string instanceId;
    std::string advertisedEndpoint;
    std::string pluginVersion;
    std::string pluginType;
    std::string metadataDigest;
    std::string modelInfo;
    std::uint64_t generation = 0;
    std::string leaseToken;
    int port = 0;
    int catalogId = -1;
    std::vector<std::string> functions;
    bool legacy = false;
    std::chrono::steady_clock::time_point leaseExpiresAt;

    /** @brief 提取用于条件操作的实例身份 */
    PluginRouteIdentity Identity() const;
};

enum class PluginRegistrationStatus
{
    kRegistered,
    kIdempotent,
    kConflict,
    kInvalid,
};

/**
 * @brief 注册结果
 */
struct PluginRegistrationResult
{
    PluginRegistrationStatus status = PluginRegistrationStatus::kInvalid;
    PluginRoute route;
    std::string message;

    bool IsSuccess() const;
    bool IsChanged() const;
};

/**
 * @class PluginRegistry
 * @brief 线程安全的插件实例目录
 */
class PluginRegistry
{
public:
    PluginRegistry() = default;
    ~PluginRegistry() = default;

    PluginRegistry(const PluginRegistry&) = delete;
    PluginRegistry& operator=(const PluginRegistry&) = delete;

    /**
     * @brief 注册或原子替换插件实例
     */
    PluginRegistrationResult Register(const PluginRegistrationClaim& claim);

    /**
     * @brief 旧注册协议兼容入口
     *
     * 旧请求被标记为 legacy，实例身份由 pluginId 与端口确定。
     */
    bool Register(const std::string& pluginId, int port, int catalogId, const std::vector<std::string>& functions);

    /**
     * @brief 按完整身份条件注销
     * @return 仅当前活动路由完全匹配时返回 true
     */
    bool Unregister(const PluginRouteIdentity& identity);

    /**
     * @brief 按执行或健康检查快照条件驱逐
     */
    bool CompareAndEvict(const PluginRouteIdentity& identity);

    /** @brief 匹配当前实例身份时延长租约 */
    bool Renew(const PluginRouteIdentity& identity, std::chrono::milliseconds leaseTtl);

    /** @brief 原子移除并返回所有已过期路由 */
    std::vector<PluginRoute> TakeExpiredRoutes();

    /**
     * @brief 兼容旧版仅 plugin_id 注销，仅允许删除 legacy 路由
     */
    bool UnregisterLegacy(const std::string& pluginId);

    /** @brief 根据 plugin_id 获取完整路由快照 */
    std::optional<PluginRoute> FindRoute(const std::string& pluginId) const;

    /** @brief 旧查询接口，仅供迁移期调用 */
    std::optional<int> FindPort(const std::string& pluginId) const;

    std::optional<std::string> FindPluginByFunction(const std::string& function) const;
    std::optional<std::string> FindPluginById(int id) const;
    std::vector<PluginRoute> ListAll() const;
    size_t Count() const;
    void Clear();

private:
    bool RemoveIfMatches(const PluginRouteIdentity& identity);
    void RemoveIndexes(const PluginRoute& route);
    void AddIndexes(const PluginRoute& route);

    mutable bthread::Mutex m_mutex;
    std::unordered_map<std::string, PluginRoute> m_routes;
    std::unordered_map<std::string, std::string> m_funcToPlugin;
    std::unordered_map<int, std::string> m_idToPlugin;
    std::uint64_t m_nextGeneration = 1;
};

}  // namespace dcp

#endif  // DCP_WORKER_PLUGIN_MANAGER_PLUGIN_REGISTRY_H
