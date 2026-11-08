/**
 * @file NodeService.h
 * @brief Master 侧 Worker 状态权威模块
 *
 * 统一维护 Worker 会话（session fencing）、心跳 TTL、路由索引和失效回调，
 * 是 Master 侧 Worker 运行状态的单一权威。
 */

#ifndef DCP_PLATFORM_NODE_NODE_SERVICE_H
#define DCP_PLATFORM_NODE_NODE_SERVICE_H

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include <bthread/bthread.h>
#include <bthread/condition_variable.h>
#include <bthread/mutex.h>

#include "NodeOptions.h"
#include "NodeReservation.h"
#include "NodeTypes.h"
#include "contracts/PluginRegistration.h"

namespace dcp {

// ==================== NodeService 配置与实现 ====================

/**
 * @brief Master 侧 Worker 状态权威
 *
 * 收敛 Worker 目录（instance_id fencing、心跳 TTL、路由索引）、路由选择策略和实例失效。
 * 维护精确发布的实时可用性与负载；发现只投影在线启用操作，完整合同用于冻结选择。
 */
class NodeService final
{
public:
    /**
     * @brief 构造 NodeService
     * @param options 心跳超时、扫描间隔和单调时钟配置
     */
    explicit NodeService(NodeServiceOptions options = {});

    /** @brief 销毁前停止后台任务，所有会话通知均已结束。 */
    ~NodeService();

    NodeService(const NodeService&) = delete;
    NodeService& operator=(const NodeService&) = delete;

    /** @brief 启动 TTL 过期扫描线程 */
    bool Start();

    /** @brief 停止 TTL 过期扫描线程 */
    void Stop();

    /** @brief 登记已由节点 Probe 验证的 执行节点实例及固定 capacity。 */
    NodeRegisterResult RegisterNode(
        const std::string& endpoint, const std::string& nodeInstanceId, std::uint32_t capacity
    );

    /** @brief 精确匹配当前实例时刷新 Worker 心跳 */
    bool TouchNode(const NodeSessionIdentity& session);

    /** @brief 在目录锁外、独立通知锁内调用待调度消费者；清空时等待已进入的通知结束。
     * 回调可读取目录，但不得重入 SetCapacityChanged 或触发同一通知；捕获须覆盖清空返回前的调用。
     */
    void SetCapacityChanged(std::function<void()> notify);

    /** @brief 在启动前或停止后绑定目录通知；调用者须先排空所有目录入口。
     * 完整组件构造后接线，禁止扫描运行时更换；回调在目录锁外执行且捕获覆盖清空前所有调用。
     */
    void ConfigureNotifications(std::function<void(const NodeSessionIdentity&)> removed, std::function<void()> changed);

    // ==================== 路由选择 ====================

    /** @brief 将已完整接收的报告移入不可变共享存储并提交。 */
    NodePluginReportResult ApplyReleaseReport(NodePluginReport report);
    /** @brief 精确匹配节点会话，原子应用完整快照。空指针拒绝，空列表撤回全部广告。
     * 快照复用同一份实例列表，旧预留只保有单实例槽；目录变更在锁外通知。
     */
    NodePluginReportResult ApplyReleaseReport(
        const NodeSessionIdentity& session, std::uint64_t reportSequence, NodePluginSnapshot instances
    );
    /** @brief 原子预留支持实际输入的实例；固定结果上限随所选实例能力返回。 */
    ReserveResult ReserveNode(const PluginSelection& selection, std::size_t inputSize);
    /** @brief 查询精确合同及单实例输入容量；不预留执行槽位，失败优先表达已启用实例的输入容量不足。 */
    NodeAdmission CheckAdmission(const PluginSelection& selection, std::size_t inputSize) const;
    /** @brief 聚合在线实例启用的注册操作和独立容量配置；pluginId 非空时先过滤。
     * 超过 maxProfiles 返回容量失败，不构造或交付部分目录。
     */
    PluginDiscoveryResult ListPluginPublications(
        std::size_t maxProfiles = std::numeric_limits<std::size_t>::max(), std::string_view pluginId = {}
    ) const;
    std::shared_ptr<const PluginReleaseSnapshot> FreezeReleases() const;
    /** @brief 同一同步边界准备根选择与结果预算，不预留资源。 */
    std::variant<RootSelection, RootSelectionFailure> PrepareRoot(const RootSelectionInput& input) const;
    // ==================== 会话失效 ====================

    /**
     * @brief 仅当 endpoint + instance_id 精确匹配当前 Worker 时移除该实例
     * @param target 预期失效的精确 Worker 调用目标
     * @return 当前实例被移除时返回 true
     */
    bool InvalidateSession(const NodeDispatchTarget& target);

    /**
     * @brief 批量移除过期会话，锁外通知目录及会话消费者；Job 与执行状态由各自拥有者收敛。
     * @return 本次实际移除的过期 Session 数量
     */
    std::size_t ExpireSessions();

    // ==================== 查询 ====================

    /** @brief 同一同步边界取得不可变报告的共享快照，供登记与投影消费并保活来源。 */
    std::vector<NodeSnapshot> CaptureSnapshot() const;

    /** @brief 当前 Worker 会话数 */
    std::size_t NodeCount() const;

    /** @brief 判断端点是否存在已登记的 Worker 会话 */
    bool HasNode(const std::string& endpoint) const;
    /** @brief 核对当前进程代次和实时租约，不能用投影或仅 endpoint 判断。 */
    bool IsCurrent(const NodeSessionIdentity& session) const;

private:
    friend class NodeRegistration;
    NodeRegistrationChange CommitRegistration(
        const std::string& endpoint, const std::string& instanceId, std::uint32_t capacity
    );
    void PublishRegistration(const NodeRegistrationChange& change);
    void NotifyDirectoryChanged() const;
    /**
     * @brief 向装配层发出会话移除事件，使其清理客户端缓存
     * @note 必须在目录锁**外**调用；回调为空时不做任何事
     */
    void NotifySessionRemoved(const NodeSessionIdentity& session) const;
    static void* ExpiryRoutine(void* argument);

    NodeServiceOptions m_options;
    std::shared_ptr<NodeDirectoryOwner> m_owner;

    std::atomic<bool> m_running{false};
    bool m_sweepStarted = false;
    bthread_t m_sweepBthread{};
    bthread::Mutex m_lifecycleMutex;
    bthread::Mutex m_waitMutex;
    bthread::ConditionVariable m_waitCondition;
};

}  // namespace dcp

#endif  // DCP_PLATFORM_NODE_NODE_SERVICE_H
