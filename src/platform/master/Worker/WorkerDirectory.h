/** @brief Master Worker 目录、路由与容量业务规则 */
#ifndef DCP_MASTER_WORKER_WORKER_DIRECTORY_H
#define DCP_MASTER_WORKER_WORKER_DIRECTORY_H
#include <chrono>
#include <map>
#include <memory>
#include <unordered_map>

#include "WorkerTypes.h"
#include "common/Execution/ExecutionContract.h"

namespace dcp {
using WorkerServiceTimePoint = std::chrono::steady_clock::time_point;
class WorkerSlot;
struct WorkerLease
{
    std::shared_ptr<WorkerSlot> slot;
    PluginDescriptor descriptor{};
    /** @brief 按需复制固定实例目标；目标字段在槽位创建后不再改变 */
    WorkerDispatchTarget Target() const;
};
struct WorkerProjection
{
    WorkerSession session;
    std::uint64_t sequence = 0;
    std::vector<PluginDescriptor> descriptors{};
    bool online = false;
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
    WorkerRegistrationChange RegisterWorker(
        const std::string& endpoint, const std::string& workerInstanceId, std::uint32_t capacity,
        WorkerServiceTimePoint now
    );
    bool TouchWorker(const WorkerSession& session, WorkerServiceTimePoint now);
    /** @brief 原子应用完整发布与实例容量 profile 集合，不合并互不相容的容量字段。 */
    WorkerReportChange ApplyReleaseReport(const WorkerPluginReport& report, WorkerServiceTimePoint now);
    std::variant<WorkerLease, ReserveFailure> ReserveWorker(
        const PluginSelection& selection, std::size_t inputBytes, std::size_t maxResultBytes, WorkerServiceTimePoint now
    );
    WorkerAdmission CheckAdmission(
        const PluginSelection& selection, std::size_t inputBytes, std::size_t maxResultBytes, WorkerServiceTimePoint now
    ) const;
    std::vector<PluginDescriptor> ListPluginDescriptors(WorkerServiceTimePoint now) const;
    void Release(const std::shared_ptr<WorkerSlot>& slot) noexcept;
    std::optional<WorkerProjection> InvalidateSession(const WorkerDispatchTarget& target);
    std::vector<WorkerProjection> ExpireSessions(WorkerServiceTimePoint now);
    /** @brief 完整当前状态，用于后台运维对账；不含已移除会话。 */
    std::vector<WorkerProjection> CaptureProjection() const;
    std::size_t WorkerCount() const;
    bool HasWorker(const std::string& endpoint) const;

private:
    struct WorkerState
    {
        std::string instanceId;
        std::vector<PluginDescriptor> reportedDescriptors;
        WorkerServiceTimePoint lastHeartbeatAt;
        bool hasPluginReport = false;
        std::uint64_t reportSequence = 0;
        std::shared_ptr<WorkerSlot> slot;
    };

    struct WorkerRouteBucket
    {
        std::vector<std::shared_ptr<WorkerSlot>> workers;
        std::size_t roundRobinCursor = 0;
    };

    void AddWorkerRoutes(const WorkerState& state);
    void RemoveWorkerRoutes(const WorkerState& state);
    bool IsExpired(const WorkerState& state, WorkerServiceTimePoint now) const;
    static bool HasElapsed(WorkerServiceTimePoint start, std::chrono::milliseconds timeout, WorkerServiceTimePoint now);
    static std::shared_ptr<WorkerSlot> MakeWorkerSlot(
        const std::string& endpoint, const std::string& instanceId, std::uint32_t capacity
    );
    std::chrono::milliseconds m_heartbeatTimeout;
    std::unordered_map<std::string, WorkerState> m_workers;
    std::map<std::pair<std::string, std::string>, WorkerRouteBucket> m_workersByRelease;
    std::uint64_t m_projectionSequence = 0;
};
}  // namespace dcp
#endif
