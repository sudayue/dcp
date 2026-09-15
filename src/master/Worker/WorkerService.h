/**
 * @file WorkerService.h
 * @brief Master 侧 Worker 状态权威模块
 *
 * 统一维护 Worker 会话（session fencing）、心跳 TTL、路由索引和失效回调，
 * 是 Master 侧 Worker 运行状态的单一权威。
 */

#ifndef DCP_MASTER_WORKER_WORKER_SERVICE_H
#define DCP_MASTER_WORKER_WORKER_SERVICE_H

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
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

#include "common/Execution/ExecutionContract.h"

#include "Runtime/RuntimeDb.h"
#include "Worker/WorkerTypes.h"

namespace dcp {

class RuntimeDb;

// ==================== WorkerService 配置与实现 ====================

using WorkerServiceTimePoint = std::chrono::steady_clock::time_point;
using WorkerServiceClockNow = std::function<WorkerServiceTimePoint()>;

/** @brief WorkerService 配置选项 */
struct WorkerServiceOptions
{
    std::chrono::milliseconds heartbeatTimeout{15000};
    std::chrono::milliseconds expirySweepInterval{1000};
    WorkerServiceClockNow clockNow = []() { return std::chrono::steady_clock::now(); };
};

/**
 * @brief Master 侧 Worker 状态权威
 *
 * 收敛 Worker 目录（instance_id fencing、心跳 TTL、路由索引）、路由选择策略和实例失效。
 * 维护 route_key 维度的实时可用性与负载，并存储 PluginInfo 供模型/算法展示。
 */
class WorkerService final
{
public:
    /**
     * @brief 构造 WorkerService
     * @param options 心跳超时、扫描间隔和单调时钟配置
     * @param runtimeDb 运行时运维投影数据库
     */
    WorkerService(WorkerServiceOptions options, RuntimeDb& runtimeDb);

    WorkerService(const WorkerService&) = delete;
    WorkerService& operator=(const WorkerService&) = delete;

    /** @brief 启动 TTL 过期扫描线程 */
    bool Start();

    /** @brief 停止 TTL 过期扫描线程 */
    void Stop();

    /** @brief 登记已由 WorkerProbe 验证的 v2 Worker 实例及固定 capacity */
    WorkerRegisterResult RegisterWorkerV2(const std::string& endpoint, const std::string& workerInstanceId,
                                          std::uint32_t capacity);

    /** @brief 精确匹配当前实例时刷新 Worker 心跳 */
    bool TouchWorker(const WorkerSession& session);

    /** @brief 精确匹配当前实例时原子替换其完整逻辑 Plugin 集合 */
    WorkerPluginReportResult ApplyPluginReport(const WorkerPluginReport& report);

    // ==================== 路由选择 ====================

    /** @brief 按 v2 Plugin 报告原子选择 Worker 并占用一个调度容量 */
    ReserveResult ReserveWorker(const execution_contract::RouteKey& routeKey);

    // ==================== 会话失效 ====================

    /**
     * @brief 仅当 endpoint + instance_id 精确匹配当前 Worker 时移除该实例
     * @param target 预期失效的精确 Worker 调用目标
     * @return 当前实例被移除时返回 true
     */
    bool InvalidateSession(const WorkerDispatchTarget& target);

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

    /** @brief 将有效 Worker Plugin 集合中的 plugin_id 解析为 route_key */
    ModelLookupResult ResolveModel(std::int64_t pluginId) const;

    /** @brief 聚合在线 Worker v2 报告的逻辑 Plugin，按 PluginKey 去重并稳定排序 */
    std::vector<PluginInfo> ListPlugins() const;

private:
    struct WorkerState
    {
        std::string instanceId;
        std::vector<PluginInfo> reportedPlugins;
        WorkerServiceTimePoint lastHeartbeatAt;
        bool hasPluginReport = false;
        std::shared_ptr<WorkerSlot> slot;
    };

    struct RemovedWorker
    {
        WorkerSession session;
        std::uint64_t projectionSequence = 0;
    };

    struct WorkerRouteBucket
    {
        std::vector<std::shared_ptr<WorkerSlot>> workers;
        std::size_t roundRobinCursor = 0;
    };

    void AddWorkerRoutesLocked(const WorkerState& state);
    void RemoveWorkerRoutesLocked(const WorkerState& state);
    bool IsFresh(const WorkerState& state, WorkerServiceTimePoint now) const;
    bool IsExpired(const WorkerState& state, WorkerServiceTimePoint now) const;
    static bool HasElapsed(WorkerServiceTimePoint start, std::chrono::milliseconds timeout, WorkerServiceTimePoint now);
    void ProjectWorker(const WorkerSession& session, std::uint64_t sequence);
    void ProjectPlugins(const WorkerSession& session, std::uint64_t sequence, const std::vector<PluginInfo>& plugins);
    void ProjectOffline(const WorkerSession& session, std::uint64_t sequence);
    std::vector<RemovedWorker> RemoveExpiredWorkersLocked();
    static void* ExpiryRoutine(void* argument);

    WorkerServiceOptions m_options;
    RuntimeDb& m_runtimeDb;
    mutable bthread::Mutex m_mutex;
    std::unordered_map<std::string, WorkerState> m_workers;
    std::map<execution_contract::RouteKey, WorkerRouteBucket> m_workersByRoute;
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
