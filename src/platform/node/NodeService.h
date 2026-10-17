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
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <bthread/bthread.h>
#include <bthread/condition_variable.h>
#include <bthread/mutex.h>

#include "NodeOptions.h"
#include "NodeReservation.h"
#include "NodeTypes.h"
#include "contracts/PluginContract.h"

namespace dcp {

// ==================== NodeService 配置与实现 ====================

/**
 * @brief Master 侧 Worker 状态权威
 *
 * 收敛 Worker 目录（instance_id fencing、心跳 TTL、路由索引）、路由选择策略和实例失效。
 * 维护精确发布的实时可用性与负载，并聚合完整 PluginDefinition 供发现和选择。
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

    /** @brief 登记已由节点 Probe 验证的 v12 执行节点实例及固定 capacity。 */
    NodeRegisterResult RegisterNode(
        const std::string& endpoint, const std::string& nodeInstanceId, std::uint32_t capacity,
        std::uint32_t computeCapacity = 4
    );

    /** @brief 精确匹配当前实例时刷新 Worker 心跳 */
    bool TouchNode(const NodeSessionIdentity& session);

    /** @brief 锁外合并通知待调度消费者；清空时等待已进入的通知结束。 */
    void SetCapacityChanged(std::function<void()> notify);

    // ==================== 路由选择 ====================

    /** @brief 精确匹配 Worker 会话后，原子替换完整发布及其独立容量配置。 */
    NodePluginReportResult ApplyReleaseReport(const NodePluginReport& report);
    /** @brief 预留支持完整合同及单个实际容量 profile 的 Worker；不拼接多个实例的字节上限。 */
    ReserveResult ReserveNode(const PluginSelection& selection, std::size_t inputSize, std::size_t maxResultSize);
    /** @brief 原子预留子任务实例，并把其能力裁剪后的结果上限保留在预留中。 */
    ReserveResult ReserveChildNode(const PluginSelection& selection, std::size_t inputSize, std::size_t maxResultSize);
    /** @brief 查询单个实例容量配置支持的完整操作或失败原因；不预留执行槽位。 */
    NodeAdmission CheckAdmission(const PluginSelection& selection, std::size_t inputSize, std::size_t maxResultSize)
        const;
    /** @brief 聚合在线 Worker 的精确发布，按发布标识去重并稳定排序。 */
    std::vector<PluginDefinition> ListPluginPublications() const;
    std::vector<PluginDefinition> ListPublicPluginPublications() const;
    std::shared_ptr<const PluginReleaseSnapshot> FreezeReleases() const;
    /** @brief 同一同步边界准备公开根选择与结果预算，不预留资源。 */
    std::variant<RootSelection, RootSelectionFailure> PreparePublicRoot(
        const std::string& pluginId, PayloadEncoding inputEncoding, std::size_t inputSize, std::size_t maxResultSize
    ) const;
    // ==================== 会话失效 ====================

    /**
     * @brief 仅当 endpoint + instance_id 精确匹配当前 Worker 时移除该实例
     * @param target 预期失效的精确 Worker 调用目标
     * @return 当前实例被移除时返回 true
     */
    bool InvalidateSession(const NodeDispatchTarget& target);

    /**
     * @brief 批量移除过期会话，并在一次注册表扫描中收敛关联 Job
     * @return 本次实际移除的过期 Session 数量
     */
    std::size_t ExpireSessions();

    // ==================== 查询 ====================

    /** @brief 同一同步边界取得完整拥有型快照，供登记与投影消费。 */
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
        const std::string& endpoint, const std::string& instanceId, std::uint32_t capacity,
        std::uint32_t computeCapacity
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
