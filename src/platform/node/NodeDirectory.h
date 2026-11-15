/** @brief Master Worker 目录、路由与容量业务规则 */
#ifndef DCP_PLATFORM_NODE_NODE_DIRECTORY_H
#define DCP_PLATFORM_NODE_NODE_DIRECTORY_H
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

#include "NodeReportLimits.h"
#include "NodeTypes.h"
#include "contracts/PluginRegistration.h"
#include "contracts/PluginVersion.h"

namespace dcp {
class NodeSlot;
class NodePluginSlot;
/** @brief 外围串行使用的一次容量释放权；必须移动交给 Release 或 NodeReservation。 */
class NodeLease
{
public:
    NodeLease(NodeLease&&) noexcept = default;
    NodeLease(const NodeLease&) = delete;
    NodeLease& operator=(const NodeLease&) = delete;
    /** @brief 按需复制固定实例目标；目标字段在槽位创建后不再改变 */
    NodeDispatchTarget Target() const;

private:
    friend class NodeDirectory;
    friend class NodeReservation;
    NodeLease(
        std::shared_ptr<NodeSlot> slot, std::shared_ptr<NodePluginSlot> pluginSlot, EnabledOperation operation
    ) noexcept;
    NodeLease& operator=(NodeLease&&) noexcept = default;

    std::shared_ptr<NodeSlot> m_slot;
    std::shared_ptr<NodePluginSlot> m_pluginSlot;
    EnabledOperation m_operation;
};
struct NodeRegistrationChange
{
    NodeRegisterResult result;
    bool directoryChanged = false;
};
/** @brief 外围所有者串行访问的唯一 Worker 状态表 */
class NodeDirectory
{
public:
    explicit NodeDirectory(std::chrono::milliseconds heartbeatTimeout);
    NodeDirectory(const NodeDirectory&) = delete;
    NodeDirectory& operator=(const NodeDirectory&) = delete;
    NodeDirectory(NodeDirectory&&) = delete;
    NodeDirectory& operator=(NodeDirectory&&) = delete;
    /** @brief 同 UUID 失租重登记先撤旧广告并保留在途槽位；须新完整报告校验后恢复路由。 */
    NodeRegistrationChange RegisterNode(
        const std::string& endpoint, const std::string& nodeInstanceId, std::uint32_t capacity, NodeServiceTimePoint now
    );
    /** @brief 仅为未失租的准确会话续租；失租后须重新登记并提交完整报告。 */
    bool TouchNode(const NodeSessionIdentity& session, NodeServiceTimePoint now);
    /** @brief 仅对未失租的准确登记会话原子应用完整报告，不合并互不相容的实例容量。 */
    NodePluginReportResult ApplyReleaseReport(
        const NodeSessionIdentity& session, std::uint64_t reportSequence, NodePluginSnapshot instances,
        NodeServiceTimePoint now
    );
    /** @brief 原子选择支持实际输入的实例并预留容量，结果上限由该实例固定能力维护。 */
    std::variant<NodeLease, ReserveFailure> ReserveNode(
        const PluginSelection& selection, std::size_t inputSize, NodeServiceTimePoint now
    );
    /** @brief 查询在线精确合同及单实例输入容量；成功优先，其次容量不足、未启用、合同缺失，不预留信用。 */
    NodeAdmission CheckAdmission(const PluginSelection& selection, std::size_t inputSize, NodeServiceTimePoint now)
        const;
    /** @brief 按完整合同顺序聚合在线启用操作；pluginId 非空时只查询该插件，新增档位前检查
     * maxProfiles，超限不返回部分目录。 */
    PluginDiscoveryResult ListPluginPublications(
        NodeServiceTimePoint now, std::size_t maxProfiles = std::numeric_limits<std::size_t>::max(),
        std::string_view pluginId = {}
    ) const;
    /** @brief 按实时租约取得最高发布；相同内容复用不可变快照，绝不按操作或容量回退。 */
    std::shared_ptr<const PluginReleaseSnapshot> FreezeReleases(NodeServiceTimePoint now) const;
    /** @brief 同一显式时点冻结版本、选择默认操作并计算支持本次输入的实例结果预算。 */
    std::variant<RootSelection, RootSelectionFailure> PrepareRoot(
        const RootSelectionInput& input, NodeServiceTimePoint now
    ) const;
    /** @brief 消费本次释放权；已移动或已消费的空令牌无副作用，不能影响其他预留。 */
    void Release(NodeLease&& lease) noexcept;
    std::optional<NodeSessionIdentity> InvalidateSession(const NodeDispatchTarget& target);
    std::vector<NodeSessionIdentity> ExpireSessions(NodeServiceTimePoint now);
    /** @brief 完整当前状态，用于后台运维对账；不含已移除会话。 */
    std::vector<NodeSnapshot> CaptureSnapshot() const;
    std::size_t NodeCount() const;
    bool HasNode(const std::string& endpoint) const;
    bool IsCurrent(const NodeSessionIdentity& session, NodeServiceTimePoint now) const;

private:
    struct WorkerState
    {
        std::string instanceId;
        std::vector<std::shared_ptr<NodePluginSlot>> reportedInstances;
        NodeServiceTimePoint lastHeartbeatAt;
        std::uint64_t reportSequence = 0;
        std::shared_ptr<NodeSlot> slot;
        NodePluginSnapshot instanceSnapshot;
    };

    struct WorkerRouteBucket
    {
        std::vector<std::shared_ptr<NodeSlot>> workers;
        std::size_t roundRobinCursor = 0;
    };
    using RouteKeyView = std::pair<std::string_view, std::string_view>;
    struct RouteKeyLess
    {
        using is_transparent = void;
        bool operator()(RouteKeyView left, RouteKeyView right) const noexcept { return left < right; }
    };

    NodePluginReportResult CommitReport(
        WorkerState& state, std::vector<std::shared_ptr<NodePluginSlot>> instances, std::uint64_t reportSequence,
        NodePluginSnapshot snapshot
    );
    void RemoveWorkerRoutes(const WorkerState& state);
    bool IsExpired(const WorkerState& state, NodeServiceTimePoint now) const;
    static bool HasElapsed(NodeServiceTimePoint start, std::chrono::milliseconds timeout, NodeServiceTimePoint now);
    std::shared_ptr<NodeSlot> MakeWorkerSlot(
        const std::string& endpoint, const std::string& instanceId, std::uint32_t capacity
    );
    std::chrono::milliseconds m_heartbeatTimeout;
    std::unordered_map<std::string, WorkerState> m_workers;
    std::map<std::pair<std::string, std::string>, std::weak_ptr<NodeSlot>> m_nodeSlots;
    std::unordered_map<std::string, std::weak_ptr<NodePluginSlot>> m_pluginSlots;
    std::map<std::pair<std::string, std::string>, WorkerRouteBucket, RouteKeyLess> m_workersByRelease;
    std::map<std::string, std::map<std::string, std::set<std::string>, PluginVersionLess>> m_versions;
    mutable std::shared_ptr<const PluginReleaseSnapshot> m_releaseSnapshot;
    mutable std::uint64_t m_releaseSnapshotSequence = 0;
    mutable NodeServiceTimePoint m_releaseSampledAt;
    mutable NodeServiceTimePoint m_releaseValidThrough;
    std::uint64_t m_projectionSequence = 0;
};
}  // namespace dcp
#endif
