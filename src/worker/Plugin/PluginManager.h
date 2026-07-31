/**
 * @file PluginManager.h
 * @brief Worker Plugin 子模块统一管理入口
 */

#ifndef DCP_WORKER_PLUGIN_PLUGIN_MANAGER_H
#define DCP_WORKER_PLUGIN_PLUGIN_MANAGER_H

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <bthread/condition_variable.h>
#include <bthread/mutex.h>

#include "Plugin/Client/PluginChannelPool.h"
#include "Plugin/Client/PluginClient.h"
#include "Plugin/Directory/PluginDirectory.h"
#include "Plugin/Health/PluginHealthMonitor.h"
#include "Plugin/Registration/PluginRegistrationService.h"
#include "Plugin/Snapshot/PluginSnapshotBuilder.h"
#include "Plugin/Store/PluginRuntimeStore.h"

namespace dcp {

struct PluginManagerOptions
{
    PluginRegistryOptions directory;                     ///< 实时目录时钟与索引策略
    PluginChannelPoolOptions channel;                    ///< Runtime RPC Channel 策略
    PluginHealthMonitorOptions health;                   ///< 健康循环策略
    std::int64_t leaseTtlMs = kDefaultPluginLeaseTtlMs;  ///< 注册租约 TTL
    PluginHandshakeOptions handshake;                    ///< 单次反向 Handshake 策略
};

enum class PluginInvocationStatus
{
    kSucceeded,
    kRouteNotFound,
    kTransportFailure,
    kRejected,
};

struct PluginInvocationResult
{
    PluginInvocationStatus status = PluginInvocationStatus::kRejected;
    std::string message;
};

/**
 * @class PluginManager
 * @brief 隐藏 Plugin 子模块所有权、生命周期与跨模块协调
 *
 * 调用方必须先配置回调和诊断 Store，再调用 Start；关闭 RPC 入口后调用 Stop。
 */
class PluginManager
{
public:
    using InstanceRemovedCallback = std::function<void(const PluginRemovedEvent&)>;

    /** @brief 按配置组装并接管全部 Plugin 子组件 */
    explicit PluginManager(PluginManagerOptions options = {});
    /** @brief 完整停止后销毁 Plugin 子模块 */
    ~PluginManager();

    /** @brief 禁止复制 Plugin 子模块 */
    PluginManager(const PluginManager&) = delete;
    /** @brief 禁止复制赋值 Plugin 子模块 */
    PluginManager& operator=(const PluginManager&) = delete;

    /** @brief 启动 Plugin 健康循环；失败时回滚已启动状态 */
    bool Start();
    /** @brief 停止健康循环但保留实时目录，供分阶段关闭使用 */
    void StopMonitoring();
    /** @brief 幂等停止 Plugin 子模块并清空实时路由与 Channel */
    void Stop();

    /** @brief 返回需要注册到 brpc Server 的协议 Adapter */
    PluginRegistrationService& RegistrationService();
    /** @brief 打开非权威运行诊断 Store */
    bool OpenRuntimeStore(const std::string& databasePath);
    /** @brief 设置对外能力变化回调 */
    void SetAlgorithmsChangedCallback(std::function<void()> callback);
    /** @brief 设置允许 Plugin 反连的主机规则 */
    void SetAllowedEndpointHosts(std::vector<std::string> allowedHosts);
    /** @brief 设置实例移除后的锁外通知 */
    void SetInstanceRemovedCallback(InstanceRemovedCallback callback);
    /** @brief 清空实例移除通知，并等待已经开始的回调全部返回 */
    void ClearInstanceRemovedCallbackAndWait();

    /** @brief 检查 route_key 是否存在有效实例 */
    bool HasPlugin(std::string_view routeKey) const;
    /** @brief 列出当前有效 route_key */
    std::vector<std::string> ListPlugins() const;
    /** @brief 返回当前有效实例数量 */
    std::size_t PluginCount() const;
    /** @brief 通过兼容 function 索引查找 route_key */
    std::optional<std::string> FindRouteKeyByFunction(std::string_view function) const;
    /** @brief 通过持久 plugin_id 查找 route_key */
    std::optional<std::string> FindRouteKeyByPluginId(std::int64_t pluginId) const;
    /** @brief 列出当前有效实例声明的全部能力 */
    std::vector<std::string> ListAlgorithms() const;
    /** @brief 原子刷新实时目录并构造能力投影 */
    WorkerPluginProjection CaptureProjection();

    /** @brief 为 route_key 选择一个精确实例，供异步 Task 固定绑定 */
    std::optional<PluginRoute> SelectRoute(std::string_view routeKey);
    /** @brief 选择 route_key 实例并执行同步计算 */
    PluginInvocationResult Calculate(std::string_view routeKey, const std::string& payloadJson,
                                     dcp::plugin::v1::CalculateExecutionResponse* response);
    /** @brief 对已固定实例启动异步执行 */
    PluginRpcResult StartExecution(const PluginRoute& route, const std::string& jobId, const std::string& payloadJson,
                                   dcp::plugin::v1::StartExecutionResponse* response);
    /** @brief 对已固定实例查询异步执行 */
    PluginRpcResult GetExecution(const PluginRoute& route, const std::string& jobId,
                                 dcp::plugin::v1::GetExecutionResponse* response);
    /** @brief 按固定任务绑定驱逐当前仍匹配的实例 */
    bool Evict(std::string_view routeKey, std::string_view instanceId, const char* reason);

private:
    /** @brief 在生命周期互斥区内停止健康循环 */
    void StopMonitoringLocked();
    /** @brief 处理目录发布的实例移除事务 */
    void HandlePluginRemoved(const PluginRemovedEvent& event);
    /** @brief 将实例写入非权威运行诊断 Store */
    void SavePlugin(const PluginRoute& route);
    /** @brief 从非权威运行诊断 Store 删除实例 */
    void DeletePlugin(const std::string& instanceId);

    PluginDirectory m_directory;
    PluginChannelPool m_channelPool;
    PluginClient m_client;
    PluginHealthMonitor m_healthMonitor;
    PluginSnapshotBuilder m_snapshotBuilder;
    PluginRegistrationService m_registrationService;
    std::unique_ptr<PluginRuntimeStore> m_runtimeStore;
    mutable bthread::Mutex m_callbackMutex;
    bthread::ConditionVariable m_callbackCondition;
    InstanceRemovedCallback m_instanceRemovedCallback;
    std::size_t m_activeInstanceRemovedCallbacks = 0;
    mutable bthread::Mutex m_lifecycleMutex;
    bool m_started = false;
    std::uint32_t m_failureThreshold = 1;
};

}  // namespace dcp

#endif  // DCP_WORKER_PLUGIN_PLUGIN_MANAGER_H
