/**
 * @file WorkerDirectory.h
 * @brief Master 侧 Worker route_key 快照目录（核心）
 *
 * 维护 route_key 维度的实时可用性与负载，并存储 Worker 上报的 PluginDescriptor
 * 用于 ListModels/ListAlgorithms 展示。route_key 为唯一身份，无 plugin_id 兼容层。
 */

#ifndef DCP_MASTER_WORKER_WORKER_DIRECTORY_H
#define DCP_MASTER_WORKER_WORKER_DIRECTORY_H

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <bthread/mutex.h>

#include "Application/Model/ModelIndex.h"
#include "Application/Plugin/PluginAvailabilityView.h"
#include "WorkerExecutionPort.h"
#include "WorkerSession.h"
#include "worker_control.pb.h"

namespace dcp {

/** @brief Worker 上报的完整插件快照（route_key 核心 + PluginDescriptor 展示载体） */
struct WorkerPluginSnapshot
{
    std::string endpoint;
    std::string workerInstanceId;
    std::uint64_t revision = 0;
    std::vector<std::string> supportedRouteKeys;
    std::uint32_t activeTasks = 0;
    std::uint32_t maxTasks = 0;
    std::vector<dcp::v1::PluginDescriptor> plugins;
};

enum class SnapshotApplyStatus
{
    kApplied,
    kDuplicate,
    kStale,
    kConflict,
    kInvalid,
};

/** @brief 快照应用结果 */
struct SnapshotApplyResult
{
    SnapshotApplyStatus status = SnapshotApplyStatus::kInvalid;
    std::string message;

    /** @brief 是否接受该快照 */
    bool IsAccepted() const;
};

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

/** @brief Worker 登记结果，实例替换时返回旧会话 */
struct WorkerRegisterResult
{
    bool accepted = false;
    std::optional<WorkerSession> replacedSession;
};

/**
 * @brief 保存最新 Worker route_key 快照并提供 route_key 亲和选择
 *
 * 维护 route_key 维度的实时可用性与负载，并存储 PluginDescriptor 供模型/算法展示。
 * 不读取 SQLite 或静态端点文件。旧 revision 不得覆盖新状态；Worker 实例变化会原子
 * 清除旧实例快照。
 */
class WorkerDirectory
{
public:
    explicit WorkerDirectory(std::chrono::milliseconds snapshotTtl = std::chrono::milliseconds(45000));

    WorkerDirectory(const WorkerDirectory&) = delete;
    WorkerDirectory& operator=(const WorkerDirectory&) = delete;

    /** @brief 登记 Worker 实例；新实例会清空同 endpoint 的旧快照 */
    WorkerRegisterResult RegisterWorker(const std::string& endpoint, const std::string& workerInstanceId);

    /** @brief 仅匹配当前实例时注销 Worker */
    bool UnregisterWorker(const std::string& endpoint, const std::string& workerInstanceId);

    /** @brief 幂等应用 route_key 快照（含 PluginDescriptor 校验与模型冲突检测） */
    SnapshotApplyResult ApplySnapshot(const WorkerPluginSnapshot& snapshot);

    /** @brief 按 route_key 和负载选择新任务 Worker */
    std::optional<WorkerDispatchTarget> SelectRoute(const std::string& routeKey,
                                                    const std::unordered_set<std::string>& excludedEndpoints = {});

    /** @brief 按 route_key 和负载选择 Worker，并区分路由不存在与满载 */
    WorkerRouteSelectionResult SelectRouteForTask(const std::string& routeKey,
                                                  const std::unordered_set<std::string>& excludedEndpoints = {});

    /** @brief 判断指定 Worker 会话是否仍为当前实例且快照新鲜 */
    bool IsWorkerAvailable(const std::string& endpoint, const std::string& workerInstanceId) const;

    /** @brief 当前 Worker 会话数 */
    std::size_t WorkerCount() const;

    /** @brief 返回 endpoint 当前已接受的快照 revision，尚无快照时返回 0 */
    std::uint64_t GetAcceptedSnapshotRevision(const std::string& endpoint) const;

    /** @brief 判断端点是否存在已登记的 Worker 会话 */
    bool HasWorker(const std::string& endpoint) const;

    /** @brief 列出有效 Worker 快照中的 ModelManager 模型 */
    std::vector<ModelDescriptor> ListModels() const;

    /** @brief 聚合有效 Worker 快照中的算法可用性 */
    std::vector<AlgorithmAvailability> ListAlgorithms() const;

private:
    struct WorkerState
    {
        std::string instanceId;
        std::uint64_t revision = 0;
        std::vector<std::string> supportedRouteKeys;
        std::uint32_t activeTasks = 0;
        std::uint32_t maxTasks = 0;
        std::vector<dcp::v1::PluginDescriptor> plugins;
        std::chrono::steady_clock::time_point updatedAt;
        bool hasSnapshot = false;
    };

    bool IsFresh(const WorkerState& state, std::chrono::steady_clock::time_point now) const;
    static bool SnapshotsEqual(const WorkerState& state, const WorkerPluginSnapshot& snapshot);
    static bool IsValidPlugin(const dcp::v1::PluginDescriptor& plugin);
    bool HasModelConflict(const WorkerPluginSnapshot& snapshot) const;
    void AddWorkerRoutes(const std::string& endpoint, const WorkerState& state);
    void RemoveWorkerRoutes(const std::string& endpoint, const WorkerState& state);

    std::chrono::milliseconds m_snapshotTtl;
    mutable bthread::Mutex m_mutex;
    std::unordered_map<std::string, WorkerState> m_workers;
    std::unordered_map<std::string, std::unordered_set<std::string>> m_workerEndpointsByRoute;
    std::unordered_map<std::string, std::size_t> m_roundRobinCursorByRoute;
};

}  // namespace dcp

#endif  // DCP_MASTER_WORKER_WORKER_DIRECTORY_H
