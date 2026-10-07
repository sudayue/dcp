/**
 * @file WorkerService.h
 * @brief Master 侧 Worker 状态权威模块
 *
 * 统一维护 Worker 会话（session fencing）、心跳 TTL、路由索引和失效回调，
 * 是 Master 侧 Worker 运行状态的单一权威。
 */

#ifndef DCP_PLATFORM_RUNTIME_NODE_WORKER_SERVICE_H
#define DCP_PLATFORM_RUNTIME_NODE_WORKER_SERVICE_H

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

#include "WorkerOptions.h"
#include "WorkerReservation.h"
#include "common/Execution/ExecutionContract.h"
#include "core/node/WorkerTypes.h"
#include "runtime/projection/RuntimeDb.h"

namespace dcp {

class RuntimeDb;

// ==================== WorkerService 配置与实现 ====================

/**
 * @brief Master 侧 Worker 状态权威
 *
 * 收敛 Worker 目录（instance_id fencing、心跳 TTL、路由索引）、路由选择策略和实例失效。
 * 维护精确发布的实时可用性与负载，并聚合完整 PluginDescriptor 供发现和选择。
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

    /** @brief 销毁前停止后台任务，调用者须保持 RuntimeDb 存活。 */
    ~WorkerService();

    WorkerService(const WorkerService&) = delete;
    WorkerService& operator=(const WorkerService&) = delete;

    /** @brief 启动 TTL 过期扫描线程 */
    bool Start();

    /** @brief 停止 TTL 过期扫描线程 */
    void Stop();

    /** @brief 登记已由 WorkerProbe 验证的 v3 Worker 实例及固定 capacity。 */
    WorkerRegisterResult RegisterWorker(
        const std::string& endpoint, const std::string& workerInstanceId, std::uint32_t capacity
    );

    /** @brief 精确匹配当前实例时刷新 Worker 心跳 */
    bool TouchWorker(const WorkerSession& session);

    // ==================== 路由选择 ====================

    /** @brief 精确匹配 Worker 会话后，原子替换完整发布及其独立容量配置。 */
    WorkerPluginReportResult ApplyReleaseReport(const WorkerPluginReport& report);
    /** @brief 预留支持完整合同及单个实际容量 profile 的 Worker；不拼接多个实例的字节上限。 */
    ReserveResult ReserveWorker(const PluginSelection& selection, std::size_t inputBytes, std::size_t maxResultBytes);
    /** @brief 只查询指定发布索引，返回单个实际容量 profile 的输出合同。 */
    WorkerAdmission CheckAdmission(const PluginSelection& selection, std::size_t inputBytes, std::size_t maxResultBytes)
        const;
    /** @brief 聚合在线 Worker 的精确发布，按发布标识去重并稳定排序。 */
    std::vector<PluginDescriptor> ListPluginDescriptors() const;
    std::vector<PluginDescriptor> ListPublicPluginDescriptors() const;
    std::optional<std::string> ResolveDataProducer(
        const std::string& nodeInstanceId, const std::string& producerInstanceId
    ) const;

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

    /** @brief 当前变化是否已成功投影；连接可用不代表投影已经收敛。 */
    bool IsProjectionConverged() const;
    /** @brief 不等待 SQLite 写锁，查询最近一次连接写入状态。 */
    bool IsProjectionAvailable() const;
    /** @brief 等待最近变化收敛，超时返回 false；不参与业务路由。 */
    bool WaitProjection(std::chrono::milliseconds timeout) const;

    /** @brief 当前 Worker 会话数 */
    std::size_t WorkerCount() const;

    /** @brief 判断端点是否存在已登记的 Worker 会话 */
    bool HasWorker(const std::string& endpoint) const;
    /** @brief 核对当前进程代次和实时租约，不能用投影或仅 endpoint 判断。 */
    bool IsCurrent(const WorkerSession& session) const;

private:
    friend class WorkerRegistration;
    WorkerRegistrationChange CommitRegistration(
        const std::string& endpoint, const std::string& instanceId, std::uint32_t capacity
    );
    void PublishRegistration(const WorkerRegistrationChange& change);
    struct Projection;
    std::unique_ptr<Projection> m_projection;
    /**
     * @brief 向装配层发出会话移除事件，使其清理客户端缓存
     * @note 必须在目录锁**外**调用；回调为空时不做任何事
     */
    void NotifySessionRemoved(const WorkerSession& session) const;
    static void* ExpiryRoutine(void* argument);

    WorkerServiceOptions m_options;
    RuntimeDb& m_runtimeDb;
    std::shared_ptr<WorkerDirectoryOwner> m_owner;

    std::atomic<bool> m_running{false};
    bool m_sweepStarted = false;
    bthread_t m_sweepBthread{};
    bthread::Mutex m_lifecycleMutex;
    bthread::Mutex m_waitMutex;
    bthread::ConditionVariable m_waitCondition;
};

}  // namespace dcp

#endif  // DCP_PLATFORM_RUNTIME_NODE_WORKER_SERVICE_H
