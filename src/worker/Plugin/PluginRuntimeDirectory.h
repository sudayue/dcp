/**
 * @file PluginRuntimeDirectory.h
 * @brief Worker 实时 Plugin 实例目录
 */

#ifndef DCP_WORKER_PLUGIN_MANAGER_PLUGIN_RUNTIME_DIRECTORY_H
#define DCP_WORKER_PLUGIN_MANAGER_PLUGIN_RUNTIME_DIRECTORY_H

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <bthread/mutex.h>

#include "Client/PluginChannelPool.h"
#include "PluginRegistry.h"

namespace dcp {

enum class PluginRemovalReason
{
    kExplicitUnregister,
    kLeaseExpired,
    kHealthCheckFailed,
    kExecutionQueryFailed,
};

struct PluginRemovedEvent
{
    PluginRoute route;
    PluginRemovalReason reason = PluginRemovalReason::kLeaseExpired;
};

struct PluginDirectorySnapshot
{
    std::uint64_t sourceGeneration = 0;  ///< 目录内容来源代次
    std::vector<PluginRoute> routes;     ///< 同一来源锁下捕获的有效路由
};

/**
 * @brief Plugin 注册协议所需的目录写入端口
 */
class PluginRegistrationPort
{
public:
    /** @brief 销毁注册写入端口 */
    virtual ~PluginRegistrationPort() = default;

    /** @brief 原子注册实例 @param claim 已校验前的注册声明 @return 类型化注册结果 */
    virtual PluginRegistrationResult Register(const PluginRegistrationClaim& claim) = 0;
    /** @brief 续租精确实例 @return route_key 和 instance_id 仍匹配时返回 true */
    virtual bool Renew(const std::string& routeKey, const std::string& instanceId,
                       std::chrono::milliseconds leaseTtl) = 0;
    /** @brief 注销精确实例 @return route_key 和 instance_id 匹配时返回 true */
    virtual bool Unregister(const std::string& routeKey, const std::string& instanceId) = 0;
};

/**
 * @brief 统一管理实时路由、租约、兼容索引和反向 Channel 生命周期
 */
class PluginRuntimeDirectory final : public PluginRegistrationPort
{
public:
    using RemovedCallback = std::function<void(const PluginRemovedEvent&)>;

    /** @brief 创建实时目录 @param registryOptions 路由索引策略 @param channelOptions Channel 策略 */
    explicit PluginRuntimeDirectory(PluginRegistryOptions registryOptions = {},
                                    PluginChannelPoolOptions channelOptions = {});
    /** @brief 销毁实时目录及 Channel 池 */
    ~PluginRuntimeDirectory() override = default;

    /** @brief 禁止复制实时目录 */
    PluginRuntimeDirectory(const PluginRuntimeDirectory&) = delete;
    /** @brief 禁止复制赋值实时目录 */
    PluginRuntimeDirectory& operator=(const PluginRuntimeDirectory&) = delete;

    /** @brief 注册实例并推进内容 generation @return 类型化注册结果 */
    PluginRegistrationResult Register(const PluginRegistrationClaim& claim) override;
    /** @brief 续租精确实例 @return route_key 和 instance_id 匹配时返回 true */
    bool Renew(const std::string& routeKey, const std::string& instanceId, std::chrono::milliseconds leaseTtl) override;
    /** @brief 注销并完成统一失效事务 @return 实际删除时返回 true */
    bool Unregister(const std::string& routeKey, const std::string& instanceId) override;

    /** @brief 条件驱逐精确实例 @return 实例快照仍匹配并删除时返回 true */
    bool Evict(const PluginInstanceSnapshot& instanceSnapshot, PluginRemovalReason reason);
    /** @brief 累加健康失败并在阈值处驱逐 @return 被驱逐的路由 */
    std::optional<PluginRoute> RecordHealthFailure(const PluginInstanceSnapshot& instanceSnapshot,
                                                   std::uint32_t threshold);
    /** @brief 清零精确实例健康失败计数 @return 实例快照仍匹配时返回 true */
    bool RecordHealthSuccess(const PluginInstanceSnapshot& instanceSnapshot);
    /** @brief 删除所有过期实例并发布失效事件 @return 被删除路由 */
    std::vector<PluginRoute> RemoveExpired();

    /** @brief 查找 route_key 的一个有效实例 */
    std::optional<PluginRoute> FindRoute(const std::string& routeKey) const;
    /** @brief 按 instance_id 查找有效实例 */
    std::optional<PluginRoute> FindInstance(const std::string& instanceId) const;
    /** @brief 为 route_key 选择有效实例 */
    std::optional<PluginRoute> SelectByRouteKey(const std::string& routeKey);
    /** @brief 由兼容 function 名解析 route_key */
    std::optional<std::string> FindRouteKeyByFunction(const std::string& function) const;
    /** @brief 由兼容 plugin_id 解析 route_key */
    std::optional<std::string> ResolveModelRouteKey(std::int64_t pluginId) const;
    /** @brief 列出全部有效实例 */
    std::vector<PluginRoute> ListAll() const;
    /** @brief 在目录来源锁内原子清理过期实例并捕获同 generation 的有效路由 */
    PluginDirectorySnapshot RefreshAndCaptureSnapshot();
    /** @brief 返回有效实例数量 */
    std::size_t Count() const;

    /** @brief 获取或创建精确实例 Channel */
    std::shared_ptr<PluginChannelEntry> GetOrCreateChannel(const PluginRoute& route);
    /** @brief 返回缓存 Channel 数量 */
    std::size_t ChannelCount() const;
    /** @brief 清空实时路由与 Channel；仅用于停机 */
    void Clear();

    /** @brief 设置锁外实例移除回调 */
    void SetRemovedCallback(RemovedCallback callback);

private:
    /** @brief 在目录锁外完成 Channel 清理和实例移除通知 */
    void CompleteRemoval(const PluginRoute& route, PluginRemovalReason reason);

    PluginRegistry m_registry;
    PluginChannelPool m_channelPool;
    mutable bthread::Mutex m_projectionMutex;
    std::uint64_t m_sourceGeneration = 0;
    mutable bthread::Mutex m_callbackMutex;
    RemovedCallback m_removedCallback;
};

}  // namespace dcp

#endif  // DCP_WORKER_PLUGIN_MANAGER_PLUGIN_RUNTIME_DIRECTORY_H
