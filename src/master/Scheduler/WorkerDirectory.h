/**
 * @file WorkerDirectory.h
 * @brief Master 侧 Worker 插件快照目录
 */

#ifndef DCP_MASTER_SCHEDULER_WORKER_DIRECTORY_H
#define DCP_MASTER_SCHEDULER_WORKER_DIRECTORY_H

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
#include "worker_control.pb.h"

namespace dcp {

/** @brief Worker 上报的完整插件快照 */
struct WorkerPluginSnapshot
{
    std::string endpoint;
    std::string workerInstanceId;
    std::uint64_t revision = 0;
    std::vector<std::string> supportedRouteKeys;
    std::uint32_t activeTasks = 0;
    std::uint32_t maxTasks = 0;
    std::vector<dcp::v1::LegacyPluginRoute> legacyPluginRoutes;
    std::vector<dcp::v1::PluginInfo> compatibilityPlugins;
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

/** @brief 插件亲和调度选出的 Worker */
struct WorkerDispatchTarget
{
    std::string endpoint;
    std::string workerInstanceId;
    std::uint64_t snapshotRevision = 0;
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

enum class LegacyRouteLookupStatus
{
    kResolved,
    kNotFound,
    kAmbiguous,
};

/** @brief 旧 plugin_id 到 route_key 的兼容解析结果 */
struct LegacyRouteLookupResult
{
    LegacyRouteLookupStatus status = LegacyRouteLookupStatus::kNotFound;
    std::string routeKey;
};

/**
 * @brief 保存最新 Worker 插件快照并提供插件亲和选择
 *
 * 本模块只维护实时可用性，不读取 SQLite 或静态端点文件。旧 revision 不得覆盖
 * 新状态；Worker 实例变化会原子清除旧实例快照。
 */
class WorkerDirectory : public ModelIndex, public PluginAvailabilityView
{
public:
    explicit WorkerDirectory(std::chrono::milliseconds snapshotTtl = std::chrono::milliseconds(45000));

    WorkerDirectory(const WorkerDirectory&) = delete;
    WorkerDirectory& operator=(const WorkerDirectory&) = delete;

    /** @brief 登记 Worker 实例；新实例会清空同 endpoint 的旧快照 */
    void RegisterWorker(const std::string& endpoint, const std::string& workerInstanceId);

    /** @brief 仅匹配当前实例时注销 Worker */
    bool UnregisterWorker(const std::string& endpoint, const std::string& workerInstanceId);

    /** @brief 幂等应用全量插件快照 */
    SnapshotApplyResult ApplySnapshot(const WorkerPluginSnapshot& snapshot);

    /** @brief 为插件选择未被排除的有效 Worker，使用逐插件轮询 */
    std::optional<WorkerDispatchTarget> Select(const std::string& pluginId,
                                               const std::unordered_set<std::string>& excludedEndpoints = {});

    /** @brief 按 route_key 和负载选择新任务 Worker */
    std::optional<WorkerDispatchTarget> SelectRoute(const std::string& routeKey,
                                                    const std::unordered_set<std::string>& excludedEndpoints = {});

    /** @brief 按 route_key 和负载选择 Worker，并区分路由不存在与满载 */
    WorkerRouteSelectionResult SelectRouteForTask(const std::string& routeKey,
                                                  const std::unordered_set<std::string>& excludedEndpoints = {});

    /** @brief 从新鲜快照解析旧 HTTP plugin_id，歧义时拒绝猜测 */
    LegacyRouteLookupResult ResolveLegacyPluginRoute(const std::string& pluginId) const;

    /** @brief 判断指定 Worker 会话是否仍为当前实例且快照新鲜 */
    bool IsWorkerAvailable(const std::string& endpoint, const std::string& workerInstanceId) const;

    /**
     * @brief 从有效 Worker 快照解析 ModelManager 的 Model ID
     * @param modelId 待解析的模型标识
     * @return 模型解析结果
     */
    ModelLookupResult ResolveModel(int modelId) const override;

    /**
     * @brief 列出有效 Worker 快照中的 ModelManager 模型
     * @return 当前活动模型描述
     */
    std::vector<ModelDescriptor> ListModels() const override;

    /**
     * @brief 聚合有效 Worker 快照中的算法可用性
     * @return 算法及其可用 Worker 数
     */
    std::vector<AlgorithmAvailability> ListAlgorithms() const override;

    /** @brief 聚合实时可用插件描述，按 plugin_id 去重 */
    std::vector<dcp::v1::PluginInfo> ListPlugins() const;

    /** @brief 当前 Worker 会话数 */
    std::size_t WorkerCount() const;

    /** @brief 判断端点是否存在已登记的 Worker 会话 */
    bool HasWorker(const std::string& endpoint) const;

private:
    struct WorkerState
    {
        std::string instanceId;
        std::uint64_t revision = 0;
        std::vector<std::string> supportedRouteKeys;
        std::uint32_t activeTasks = 0;
        std::uint32_t maxTasks = 0;
        std::vector<dcp::v1::LegacyPluginRoute> legacyPluginRoutes;
        std::vector<dcp::v1::PluginInfo> compatibilityPlugins;
        std::chrono::steady_clock::time_point updatedAt;
        bool hasSnapshot = false;
    };

    bool IsFresh(const WorkerState& state, std::chrono::steady_clock::time_point now) const;
    static bool SnapshotsEqual(const WorkerState& state, const WorkerPluginSnapshot& snapshot);
    static bool IsValidPlugin(const dcp::v1::PluginInfo& plugin);
    static bool IsValidLegacyRoute(const dcp::v1::LegacyPluginRoute& legacyRoute,
                                   const std::vector<std::string>& supportedRouteKeys);
    bool HasModelConflict(const WorkerPluginSnapshot& snapshot) const;

    std::chrono::milliseconds m_snapshotTtl;
    mutable bthread::Mutex m_mutex;
    std::unordered_map<std::string, WorkerState> m_workers;
    std::unordered_map<std::string, std::size_t> m_roundRobinCursor;
};

}  // namespace dcp

#endif  // DCP_MASTER_SCHEDULER_WORKER_DIRECTORY_H
