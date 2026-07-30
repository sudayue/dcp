/**
 * @file PluginRegistry.h
 * @brief Worker 侧多实例插件路由表
 */

#ifndef DCP_WORKER_PLUGIN_MANAGER_PLUGIN_REGISTRY_H
#define DCP_WORKER_PLUGIN_MANAGER_PLUGIN_REGISTRY_H

#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include <bthread/mutex.h>

namespace dcp {

using PluginRegistryClockNow = std::function<std::chrono::steady_clock::time_point()>;

struct PluginRegistryOptions
{
    PluginRegistryClockNow clockNow = []() { return std::chrono::steady_clock::now(); };
};

/**
 * @brief 后台 RPC 条件更新使用的实例快照
 */
struct PluginInstanceSnapshot
{
    std::string routeKey;
    std::string instanceId;
    std::string advertisedEndpoint;
    std::chrono::steady_clock::time_point leaseExpiresAt;
};

/**
 * @brief Plugin 进程提交的注册声明
 */
struct PluginRegistrationClaim
{
    std::string routeKey;
    std::string instanceId;
    std::string advertisedEndpoint;
    std::string pluginVersion;
    std::string pluginType;
    std::string metadataDigest;
    std::string modelInfo;
    std::uint32_t protocolVersion = 0;
    int port = 0;
    std::int64_t pluginId = 0;
    std::vector<std::string> functions;
    std::chrono::milliseconds leaseTtl{30000};
};

/**
 * @brief 已注册 Plugin 实例的完整路由
 */
struct PluginRoute
{
    std::string routeKey;
    std::string instanceId;
    std::string advertisedEndpoint;
    std::string pluginVersion;
    std::string pluginType;
    std::string metadataDigest;
    std::string modelInfo;
    std::uint32_t protocolVersion = 0;
    int port = 0;
    std::int64_t pluginId = 0;
    std::vector<std::string> functions;
    std::chrono::steady_clock::time_point leaseExpiresAt;
    std::uint32_t consecutiveHealthFailures = 0;

    /** @brief 提取后台条件操作所需的实例快照 */
    PluginInstanceSnapshot Snapshot() const;
};

enum class PluginRegistrationStatus
{
    kRegistered,
    kIdempotent,
    kConflict,
    kInvalid,
};

struct PluginRegistrationResult
{
    PluginRegistrationStatus status = PluginRegistrationStatus::kInvalid;
    PluginRoute route;
    std::string message;
    std::vector<PluginRoute> removedExpiredRoutes;

    bool IsSuccess() const;
    bool IsChanged() const;
};

struct PluginRegistryRefreshResult
{
    std::vector<PluginRoute> expiredRoutes;  ///< 本次维护删除的过期实例
    std::vector<PluginRoute> liveRoutes;     ///< 与本次维护使用同一时刻判定的有效实例
};

/**
 * @class PluginRegistry
 * @brief 以 instance_id 为主键并按 route_key 选择实例的线程安全目录
 */
class PluginRegistry
{
public:
    explicit PluginRegistry(PluginRegistryOptions options = {});
    ~PluginRegistry() = default;

    PluginRegistry(const PluginRegistry&) = delete;
    PluginRegistry& operator=(const PluginRegistry&) = delete;

    PluginRegistrationResult Register(const PluginRegistrationClaim& claim);

    /** @brief 仅匹配 route_key + instance_id 时注销 */
    std::optional<PluginRoute> Unregister(const std::string& routeKey, const std::string& instanceId);

    /** @brief 按后台 RPC 捕获的完整快照条件驱逐 */
    std::optional<PluginRoute> CompareAndEvict(const PluginInstanceSnapshot& instanceSnapshot);

    /** @brief 匹配 route_key 和 instance_id 且租约未过期时续租 */
    bool Renew(const std::string& routeKey, const std::string& instanceId, std::chrono::milliseconds leaseTtl);

    /** @brief 记录一次健康失败，达到阈值时原子驱逐并返回路由 */
    std::optional<PluginRoute> RecordHealthFailure(const PluginInstanceSnapshot& instanceSnapshot,
                                                   std::uint32_t threshold);

    /** @brief 成功 RPC 清零当前实例的连续健康失败次数 */
    bool RecordHealthSuccess(const PluginInstanceSnapshot& instanceSnapshot);

    std::vector<PluginRoute> TakeExpiredRoutes();
    /** @brief 使用同一时刻原子删除过期实例并捕获剩余有效路由 */
    PluginRegistryRefreshResult RefreshRoutes();

    /** @brief 按 route_key 查询，返回一个有效实例（不做轮询） */
    std::optional<PluginRoute> FindRoute(const std::string& routeKey) const;

    std::optional<PluginRoute> FindInstance(const std::string& instanceId) const;
    std::optional<PluginRoute> SelectByRouteKey(const std::string& routeKey);
    std::optional<int> FindPort(const std::string& routeKey) const;
    std::optional<std::string> FindRouteKeyByFunction(const std::string& function) const;
    std::optional<std::string> ResolveModelRouteKey(std::int64_t pluginId) const;
    std::vector<PluginRoute> ListAll() const;
    size_t Count() const;
    void Clear();

private:
    std::optional<PluginRoute> RemoveIfMatches(const PluginInstanceSnapshot& instanceSnapshot);
    void AddRouteIndex(const PluginRoute& route);
    void RemoveRouteIndex(const PluginRoute& route);
    void RebuildCompatibilityIndexes(std::chrono::steady_clock::time_point now);
    bool HasLiveRouteNoLock(const std::string& routeKey, std::chrono::steady_clock::time_point now) const;
    bool HasStableDescriptorConflict(const PluginRegistrationClaim& claim) const;
    static bool IsSameClaim(const PluginRoute& route, const PluginRegistrationClaim& claim);
    static bool IsSameSnapshot(const PluginRoute& route, const PluginInstanceSnapshot& instanceSnapshot);

    mutable bthread::Mutex m_mutex;
    PluginRegistryOptions m_options;
    std::unordered_map<std::string, PluginRoute> m_instances;
    std::unordered_map<std::string, std::vector<std::string>> m_routeInstances;
    std::unordered_map<std::string, std::size_t> m_routeRoundRobinCursor;
    std::unordered_map<std::string, std::string> m_funcToRoute;
    std::unordered_map<std::int64_t, std::string> m_pluginIdToRoute;
};

}  // namespace dcp

#endif  // DCP_WORKER_PLUGIN_MANAGER_PLUGIN_REGISTRY_H
