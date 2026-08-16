/**
 * @file WorkerTypes.h
 * @brief Master 进程内 Worker 会话与调度目标类型（无 Proto 依赖）
 */

#ifndef DCP_MASTER_WORKER_WORKER_TYPES_H
#define DCP_MASTER_WORKER_WORKER_TYPES_H

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_set>
#include <vector>

#include "Plugin/PluginIdentity.h"

namespace dcp {

/** @brief 由 endpoint 和不可复用 instanceId 共同标识的 Worker 会话 */
struct WorkerSession
{
    std::string endpoint;
    std::string instanceId;

    bool operator==(const WorkerSession& other) const
    {
        return endpoint == other.endpoint && instanceId == other.instanceId;
    }

    bool operator!=(const WorkerSession& other) const { return !(*this == other); }
};

/** @brief WorkerSession 哈希函数 */
struct WorkerSessionHash
{
    std::size_t operator()(const WorkerSession& session) const noexcept
    {
        const auto endpointHash = std::hash<std::string>{}(session.endpoint);
        const auto instanceIdHash = std::hash<std::string>{}(session.instanceId);
        return endpointHash ^ (instanceIdHash << 1U);
    }
};

using WorkerSessionSet = std::unordered_set<WorkerSession, WorkerSessionHash>;

/** @brief 一次 Worker 调用的固定目标 */
struct WorkerDispatchTarget
{
    std::string endpoint;
    std::string workerInstanceId;
};

/** @brief 单个 Worker 进程实例的调度容量槽 */
struct WorkerSlot
{
    std::string endpoint;
    std::string instanceId;
    std::uint32_t capacity = 0;
    std::atomic<std::uint32_t> active{0};
};

/**
 * @brief 一次 Worker 调度容量预留
 *
 * move-only 对象析构时精确释放其持有的旧实例 slot；Worker 替换不会改变释放目标。
 */
class WorkerReservation
{
public:
    WorkerReservation(WorkerReservation&& other) noexcept;
    WorkerReservation& operator=(WorkerReservation&& other) noexcept;
    ~WorkerReservation() noexcept;

    WorkerReservation(const WorkerReservation&) = delete;
    WorkerReservation& operator=(const WorkerReservation&) = delete;

    /** @brief 返回本次预留固定的 Worker 调用目标 */
    WorkerDispatchTarget Target() const;

private:
    friend class WorkerService;

    explicit WorkerReservation(std::shared_ptr<WorkerSlot> slot);
    void Release() noexcept;

    std::shared_ptr<WorkerSlot> m_slot;
};

/** @brief 插件类型 */
enum class PluginKind
{
    kModel,
    kHost,
};

/** @brief 内部插件视图（Proto 无关，由 WorkerReportRpc 逐字段转换） */
struct PluginView
{
    std::string instanceId;
    std::string rpcEndpoint;
    std::int64_t processId = 0;
    std::int64_t pluginId = 0;
    std::string contractDigest;
    PluginKind kind = PluginKind::kModel;
    std::vector<std::string> capabilities;
    std::string modelInfoJson;
    std::string routeKey;

    bool operator==(const PluginView& other) const
    {
        return instanceId == other.instanceId && rpcEndpoint == other.rpcEndpoint && processId == other.processId &&
               pluginId == other.pluginId && contractDigest == other.contractDigest && kind == other.kind &&
               capabilities == other.capabilities && modelInfoJson == other.modelInfoJson && routeKey == other.routeKey;
    }

    bool operator!=(const PluginView& other) const { return !(*this == other); }
};

/** @brief Worker 上报的完整插件快照 */
struct WorkerSnapshot
{
    std::string endpoint;
    std::string workerInstanceId;
    std::uint64_t revision = 0;
    std::vector<std::string> supportedRouteKeys;
    std::uint32_t activeTasks = 0;
    std::uint32_t maxTasks = 0;
    std::vector<PluginView> plugins;
};

/** @brief Worker 快照应用状态 */
enum class SnapshotApplyStatus
{
    kApplied,
    kDuplicate,
    kStale,
    kConflict,
    kUnregistered,
    kInstanceMismatch,
    kInvalid,
};

/** @brief Worker 快照应用结果 */
struct SnapshotApplyResult
{
    SnapshotApplyStatus status = SnapshotApplyStatus::kInvalid;
    std::string message;

    /** @brief 是否接受该快照 */
    bool IsAccepted() const;
};

/** @brief route_key 调度选择状态 */
enum class WorkerRouteSelectionStatus
{
    kReady,
    kNotFound,
    kUnavailable,
};

/** @brief route_key 调度选择结果 */
struct WorkerRouteSelectionResult
{
    WorkerRouteSelectionStatus status = WorkerRouteSelectionStatus::kNotFound;
    std::optional<WorkerDispatchTarget> target;
};

/** @brief route_key 原子预留结果 */
struct WorkerReservationResult
{
    WorkerRouteSelectionStatus status = WorkerRouteSelectionStatus::kNotFound;
    std::optional<WorkerReservation> reservation;
};

/** @brief Worker 登记状态 */
enum class WorkerRegisterStatus
{
    kAccepted,
    kEndpointOccupied,
    kInvalid,
};

/** @brief Worker 登记模式 */
enum class WorkerRegisterMode
{
    kReplaceExisting,
    kOnlyIfAbsent,
};

/** @brief Worker 登记结果，实例替换时返回旧会话 */
struct WorkerRegisterResult
{
    WorkerRegisterStatus status = WorkerRegisterStatus::kInvalid;
    bool accepted = false;
    std::optional<WorkerSession> replacedSession;
};

/** @brief Worker v2 控制面提交的完整逻辑 Plugin 集合 */
struct WorkerPluginReport
{
    WorkerSession session;
    std::vector<PluginInfo> plugins;
};

/** @brief 完整逻辑 Plugin 集合应用结果 */
struct WorkerPluginReportResult
{
    bool accepted = false;
    std::string message;
};

/** @brief plugin_id 查询状态 */
enum class ModelLookupStatus
{
    kResolved,
    kNotFound,
    kConflict,
};

/** @brief 当前有效模型的只读描述 */
struct ModelDescriptor
{
    std::int64_t pluginId = -1;
    std::string routeKey;
    std::string modelInfoJson;
};

/** @brief plugin_id 解析结果 */
struct ModelLookupResult
{
    ModelLookupStatus status = ModelLookupStatus::kNotFound;
    std::string routeKey;
};

/** @brief 算法当前可用性 */
struct AlgorithmAvailability
{
    std::string name;
    int workerCount = 0;
};

/** @brief Master→Worker 调用归一化状态（唯一内部失败分类） */
enum class WorkerCallStatus
{
    kOk,
    kAlreadyExists,
    kNotFound,
    kInvalidArgument,
    kCapacityExhausted,
    kRejected,
    kUnavailable,
    kTransportFailure,
    kInstanceMismatch,
    kIndeterminate,
    kInternal,
};

}  // namespace dcp

#endif  // DCP_MASTER_WORKER_WORKER_TYPES_H
