/** @brief Master Worker 目录、路由与容量业务规则 */
#ifndef DCP_PLATFORM_NODE_NODE_DIRECTORY_H
#define DCP_PLATFORM_NODE_NODE_DIRECTORY_H
#include <chrono>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <unordered_map>

#include "NodeTypes.h"
#include "contracts/PluginContract.h"

namespace dcp {
using NodeServiceTimePoint = std::chrono::steady_clock::time_point;
class NodeSlot;
class NodePluginSlot;
struct NodeLease
{
    std::shared_ptr<NodeSlot> slot;
    std::shared_ptr<NodePluginSlot> pluginSlot;
    bool compute = false;
    std::size_t maxResultSize = 0;  ///< 本次实际预留实例冻结的结果上限，字节。
    /** @brief 按需复制固定实例目标；目标字段在槽位创建后不再改变 */
    NodeDispatchTarget Target() const;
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
    NodeRegistrationChange RegisterNode(
        const std::string& endpoint, const std::string& nodeInstanceId, std::uint32_t capacity,
        NodeServiceTimePoint now, std::uint32_t computeCapacity = 4
    );
    bool TouchNode(const NodeSessionIdentity& session, NodeServiceTimePoint now);
    /** @brief 原子应用完整发布与实例容量 profile 集合，不合并互不相容的容量字段。 */
    NodePluginReportResult ApplyReleaseReport(const NodePluginReport& report, NodeServiceTimePoint now);
    std::variant<NodeLease, ReserveFailure> ReserveNode(
        const PluginSelection& selection, std::size_t inputSize, std::size_t maxResultSize, NodeServiceTimePoint now
    );
    /** @brief 子任务按候选实例能力缩小结果上限，与目标及槽位原子冻结。 */
    std::variant<NodeLease, ReserveFailure> ReserveChildNode(
        const PluginSelection& selection, std::size_t inputSize, std::size_t maxResultSize, NodeServiceTimePoint now
    );
    /** @brief 查询在线精确合同及单实例字节容量，返回完整操作或失败原因；不占用执行槽位。 */
    NodeAdmission CheckAdmission(
        const PluginSelection& selection, std::size_t inputSize, std::size_t maxResultSize, NodeServiceTimePoint now
    ) const;
    std::vector<PluginDefinition> ListPluginPublications(NodeServiceTimePoint now) const;
    std::vector<PluginDefinition> ListPublicPluginPublications(NodeServiceTimePoint now) const;
    /** @brief 按实时租约取得最高发布；相同内容复用不可变快照，绝不按操作或容量回退。 */
    std::shared_ptr<const PluginReleaseSnapshot> FreezeReleases(NodeServiceTimePoint now) const;
    /** @brief 同一显式时点冻结版本、选择公开操作并计算支持本次输入的实例结果预算。 */
    std::variant<RootSelection, RootSelectionFailure> PreparePublicRoot(
        const std::string& pluginId, PayloadEncoding inputEncoding, std::size_t inputSize, std::size_t maxResultSize,
        NodeServiceTimePoint now
    ) const;
    void Release(const NodeLease& lease) noexcept;
    std::optional<NodeSessionIdentity> InvalidateSession(const NodeDispatchTarget& target);
    std::vector<NodeSessionIdentity> ExpireSessions(NodeServiceTimePoint now);
    /** @brief 完整当前状态，用于后台运维对账；不含已移除会话。 */
    std::vector<NodeSnapshot> CaptureSnapshot() const;
    std::size_t NodeCount() const;
    bool HasNode(const std::string& endpoint) const;
    bool IsCurrent(const NodeSessionIdentity& session, NodeServiceTimePoint now) const;

private:
    enum class ResultBudgetRule
    {
        kRequireFullBudget,
        kLimitToCapability
    };
    std::variant<NodeLease, ReserveFailure> Reserve(
        const PluginSelection& selection, std::size_t inputSize, std::size_t maxResultSize, NodeServiceTimePoint now,
        ResultBudgetRule budgetRule
    );
    std::vector<PluginDefinition> ListDescriptors(NodeServiceTimePoint now, bool publicOnly) const;
    struct WorkerState
    {
        std::string instanceId;
        std::vector<std::shared_ptr<NodePluginSlot>> reportedInstances;
        NodeServiceTimePoint lastHeartbeatAt;
        bool hasPluginReport = false;
        std::uint64_t reportSequence = 0;
        std::shared_ptr<NodeSlot> slot;
    };

    struct WorkerRouteBucket
    {
        std::vector<std::shared_ptr<NodeSlot>> workers;
        std::size_t roundRobinCursor = 0;
    };

    void AddWorkerRoutes(const WorkerState& state);
    void RemoveWorkerRoutes(const WorkerState& state);
    bool IsExpired(const WorkerState& state, NodeServiceTimePoint now) const;
    static bool HasElapsed(NodeServiceTimePoint start, std::chrono::milliseconds timeout, NodeServiceTimePoint now);
    std::shared_ptr<NodeSlot> MakeWorkerSlot(
        const std::string& endpoint, const std::string& instanceId, std::uint32_t capacity,
        std::uint32_t computeCapacity
    );
    std::chrono::milliseconds m_heartbeatTimeout;
    std::unordered_map<std::string, WorkerState> m_workers;
    std::map<std::pair<std::string, std::string>, std::weak_ptr<NodeSlot>> m_nodeSlots;
    std::unordered_map<std::string, std::weak_ptr<NodePluginSlot>> m_pluginSlots;
    std::map<std::pair<std::string, std::string>, WorkerRouteBucket> m_workersByRelease;
    std::map<std::string, std::map<std::string, std::set<std::string>, PluginVersionLess>> m_versions;
    mutable std::shared_ptr<const PluginReleaseSnapshot> m_releaseSnapshot;
    std::uint64_t m_projectionSequence = 0;
};
}  // namespace dcp
#endif
