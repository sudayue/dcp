/**
 * @file WorkerService.h
 * @brief Master 侧 Worker 状态权威模块
 *
 * 统一维护 Worker 会话、revision、TTL、路由索引和失效回调，
 * 是 Master 侧 Worker 运行状态的单一权威。
 */

#ifndef DCP_MASTER_WORKER_WORKER_SERVICE_H
#define DCP_MASTER_WORKER_WORKER_SERVICE_H

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <bthread/bthread.h>
#include <bthread/condition_variable.h>
#include <bthread/mutex.h>

#include "Worker/WorkerTypes.h"

namespace dcp {

class JobRegistry;
class RuntimeDb;

// ==================== WorkerService 配置与实现 ====================

using WorkerServiceTimePoint = std::chrono::steady_clock::time_point;
using WorkerServiceClockNow = std::function<WorkerServiceTimePoint()>;

/** @brief WorkerService 配置选项 */
struct WorkerServiceOptions
{
    std::chrono::milliseconds snapshotTtl{45000};
    std::chrono::milliseconds firstSnapshotGracePeriod{45000};
    std::chrono::milliseconds expirySweepInterval{1000};
    WorkerServiceClockNow clockNow = []() { return std::chrono::steady_clock::now(); };
};

/**
 * @brief Master 侧 Worker 状态权威
 *
 * 收敛 Worker 目录（状态表、revision、TTL、路由索引）、路由选择策略和会话失效收敛。
 * 维护 route_key 维度的实时可用性与负载，并存储 PluginDescriptor 供模型/算法展示。
 */
class WorkerService final
{
public:
    /**
     * @brief 构造 WorkerService
     * @param options TTL、宽限期、扫描间隔和单调时钟配置
     * @param jobs Job 投影注册表，用于会话失效时收敛关联 Job
     * @param runtimeDb 运行时运维投影数据库
     */
    WorkerService(WorkerServiceOptions options, JobRegistry& jobs, RuntimeDb& runtimeDb);

    WorkerService(const WorkerService&) = delete;
    WorkerService& operator=(const WorkerService&) = delete;

    /** @brief 启动 TTL 过期扫描线程 */
    bool Start();

    /** @brief 停止 TTL 过期扫描线程 */
    void Stop();

    // ==================== 注册与注销 ====================

    /** @brief 登记 Worker 实例；新实例会清空同 endpoint 的旧快照并收敛关联 Job */
    WorkerRegisterResult RegisterWorker(const std::string& endpoint, const std::string& workerInstanceId,
                                        WorkerRegisterMode mode = WorkerRegisterMode::kReplaceExisting);

    /** @brief 登记已由 WorkerProbe 验证的 v2 Worker 实例及固定 capacity */
    WorkerRegisterResult RegisterWorkerV2(const std::string& endpoint, const std::string& workerInstanceId,
                                          std::uint32_t capacity);

    /** @brief 精确匹配当前实例时刷新 Worker 心跳 */
    bool TouchWorker(const WorkerSession& session);

    /** @brief 精确匹配当前实例时原子替换其完整逻辑 Plugin 集合 */
    WorkerPluginReportResult ApplyPluginReport(const WorkerPluginReport& report);

    /** @brief 仅匹配当前实例时注销 Worker 并收敛关联 Job */
    bool UnregisterWorker(const std::string& endpoint, const std::string& workerInstanceId);

    // ==================== 快照管理 ====================

    /** @brief 幂等应用 route_key 快照（含 PluginDescriptor 校验与模型冲突检测） */
    SnapshotApplyResult ApplySnapshot(const WorkerSnapshot& snapshot);

    /** @brief 返回 endpoint 当前已接受的快照 revision，尚无快照时返回 0 */
    std::uint64_t GetAcceptedSnapshotRevision(const std::string& endpoint) const;

    // ==================== 路由选择 ====================

    /** @brief 按 route_key 和负载选择 Worker，并区分路由不存在与满载 */
    WorkerRouteSelectionResult SelectWorker(const std::string& routeKey,
                                            const std::unordered_set<std::string>& excludedEndpoints = {});

    /** @brief 按 v2 Plugin 报告原子选择 Worker 并占用一个调度容量 */
    WorkerReservationResult ReserveWorker(std::string_view routeKey);

    /** @brief 判断指定 Worker 会话是否仍为当前实例且快照新鲜 */
    bool IsWorkerAvailable(const std::string& endpoint, const std::string& workerInstanceId) const;

    // ==================== 会话失效 ====================

    /**
     * @brief compare-and-remove 会话，并结束仅绑定该旧会话的非终态 Job
     * @param target 预期失效的精确 Worker Session
     * @param errorMessage 写入关联非终态 Job 的失败原因
     * @return 目录中精确匹配的 Session 被删除时返回 true
     */
    bool InvalidateSession(const WorkerDispatchTarget& target, const std::string& errorMessage);

    /**
     * @brief 批量移除过期会话，并在一次注册表扫描中收敛关联 Job
     * @return 本次实际移除的过期 Session 数量
     */
    std::size_t ExpireSessions();

    // ==================== 查询 ====================

    /** @brief 当前 Worker 会话数 */
    std::size_t WorkerCount() const;

    /** @brief 判断端点是否存在已登记的 Worker 会话 */
    bool HasWorker(const std::string& endpoint) const;

    /** @brief 将有效 Worker 快照中的 plugin_id 解析为 route_key */
    ModelLookupResult ResolveModel(std::int64_t pluginId) const;

    /** @brief 列出有效 Worker 快照中的 ModelHost 模型 */
    std::vector<ModelDescriptor> ListModels() const;

    /** @brief 聚合有效 Worker 快照中的算法可用性 */
    std::vector<AlgorithmAvailability> ListAlgorithms() const;

    /** @brief 聚合在线 Worker v2 报告的逻辑 Plugin，按 PluginKey 去重并稳定排序 */
    std::vector<PluginInfo> ListReportedPlugins() const;

private:
    struct WorkerState
    {
        std::string instanceId;
        std::uint64_t revision = 0;
        std::vector<std::string> supportedRouteKeys;
        std::uint32_t activeTasks = 0;
        std::uint32_t maxTasks = 0;
        std::vector<PluginView> plugins;
        WorkerServiceTimePoint registeredAt;
        WorkerServiceTimePoint lastSnapshotAt;
        bool hasAcceptedSnapshot = false;
        std::uint32_t reportedCapacity = 0;
        std::vector<PluginInfo> reportedPlugins;
        WorkerServiceTimePoint lastHeartbeatAt;
        bool usesV2Control = false;
        bool hasPluginReport = false;
        std::shared_ptr<WorkerSlot> slot;
    };

    struct RemovedWorker
    {
        WorkerSession session;
        std::uint64_t projectionSequence = 0;
    };

    bool IsFresh(const WorkerState& state, WorkerServiceTimePoint now) const;
    bool IsExpired(const WorkerState& state, WorkerServiceTimePoint now) const;
    static bool HasElapsed(WorkerServiceTimePoint start, std::chrono::milliseconds timeout, WorkerServiceTimePoint now);
    static bool SnapshotsEqual(const WorkerState& state, const WorkerSnapshot& snapshot);
    static bool IsValidPlugin(const PluginView& plugin);
    bool HasModelConflict(const WorkerSnapshot& snapshot) const;
    void ProjectWorker(const WorkerSession& session, std::uint64_t sequence);
    void ProjectSnapshot(const WorkerSnapshot& snapshot, std::uint64_t sequence);
    void ProjectOffline(const WorkerSession& session, std::uint64_t sequence);
    void AddWorkerRoutes(const std::string& endpoint, const WorkerState& state);
    void RemoveWorkerRoutes(const std::string& endpoint, const WorkerState& state);
    std::vector<RemovedWorker> RemoveExpiredWorkersLocked();
    static void* ExpiryRoutine(void* argument);

    WorkerServiceOptions m_options;
    JobRegistry& m_jobs;
    RuntimeDb& m_runtimeDb;
    mutable bthread::Mutex m_mutex;
    std::unordered_map<std::string, WorkerState> m_workers;
    std::unordered_map<std::string, std::unordered_set<std::string>> m_workerEndpointsByRoute;
    std::unordered_map<std::string, std::size_t> m_roundRobinCursorByRoute;
    std::uint64_t m_projectionSequence = 0;

    std::atomic<bool> m_running{false};
    bool m_sweepStarted = false;
    bthread_t m_sweepBthread{};
    bthread::Mutex m_lifecycleMutex;
    bthread::Mutex m_waitMutex;
    bthread::ConditionVariable m_waitCondition;
};

}  // namespace dcp

#endif  // DCP_MASTER_WORKER_WORKER_SERVICE_H
