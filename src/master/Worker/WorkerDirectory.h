/** @brief Master Worker 目录、路由与容量业务规则 */
#ifndef DCP_MASTER_WORKER_WORKER_DIRECTORY_H
#define DCP_MASTER_WORKER_WORKER_DIRECTORY_H
#include <chrono>
#include <map>
#include <memory>
#include <unordered_map>
#include "common/Execution/ExecutionContract.h"
#include "WorkerTypes.h"
namespace dcp {
using WorkerServiceTimePoint = std::chrono::steady_clock::time_point;
/** @brief 不透明容量令牌；计数只能经目录操作修改 */
class WorkerSlot
{
    friend class WorkerDirectory;
    std::string endpoint;
    std::string instanceId;
    std::uint32_t capacity = 0;
    std::uint32_t active = 0;
};
struct WorkerLease
{
    WorkerDispatchTarget target;
    std::shared_ptr<WorkerSlot> slot;
};
struct WorkerProjection
{
    WorkerSession session;
    std::uint64_t sequence = 0;
    std::vector<PluginInfo> plugins;
};
struct WorkerRegistrationChange
{
    WorkerRegisterResult result;
    std::optional<WorkerProjection> projection;
};
struct WorkerReportChange
{
    WorkerPluginReportResult result;
    std::optional<WorkerProjection> projection;
};
/** @brief 外围所有者串行访问的唯一 Worker 状态表 */
class WorkerDirectory
{
public:
    explicit WorkerDirectory(std::chrono::milliseconds heartbeatTimeout);
    WorkerRegistrationChange RegisterWorkerV2(const std::string& endpoint, const std::string& workerInstanceId,
                                              std::uint32_t capacity, WorkerServiceTimePoint now);
    bool TouchWorker(const WorkerSession& session, WorkerServiceTimePoint now);
    WorkerReportChange ApplyPluginReport(const WorkerPluginReport& report, WorkerServiceTimePoint now);
    std::variant<WorkerLease, ReserveFailure> ReserveWorker(const execution_contract::RouteKey& routeKey,
                                                            WorkerServiceTimePoint now);
    void Release(const std::shared_ptr<WorkerSlot>& slot) noexcept;
    std::optional<WorkerProjection> InvalidateSession(const WorkerDispatchTarget& target);
    std::vector<WorkerProjection> ExpireSessions(WorkerServiceTimePoint now);
    std::size_t WorkerCount() const;
    bool HasWorker(const std::string& endpoint) const;
    ModelLookupResult ResolveModel(std::int64_t pluginId, WorkerServiceTimePoint now) const;
    std::vector<PluginInfo> ListPlugins(WorkerServiceTimePoint now) const;

private:
    struct WorkerState
    {
        std::string instanceId;
        std::vector<PluginInfo> reportedPlugins;
        WorkerServiceTimePoint lastHeartbeatAt;
        bool hasPluginReport = false;
        std::shared_ptr<WorkerSlot> slot;
    };

    struct WorkerRouteBucket
    {
        std::vector<std::shared_ptr<WorkerSlot>> workers;
        std::size_t roundRobinCursor = 0;
    };

    void AddWorkerRoutes(const WorkerState& state);
    void RemoveWorkerRoutes(const WorkerState& state);
    bool IsFresh(const WorkerState& state, WorkerServiceTimePoint now) const;
    bool IsExpired(const WorkerState& state, WorkerServiceTimePoint now) const;
    static bool HasElapsed(WorkerServiceTimePoint start, std::chrono::milliseconds timeout, WorkerServiceTimePoint now);
    static std::shared_ptr<WorkerSlot> MakeWorkerSlot(const std::string& endpoint, const std::string& instanceId,
                                                      std::uint32_t capacity);
    std::chrono::milliseconds m_heartbeatTimeout;
    std::unordered_map<std::string, WorkerState> m_workers;
    std::map<execution_contract::RouteKey, WorkerRouteBucket> m_workersByRoute;
    std::uint64_t m_projectionSequence = 0;
};
}  // namespace dcp
#endif
