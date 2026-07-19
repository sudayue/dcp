/**
 * @file RouteJobCoordinator.h
 * @brief Master route_key 作业协调与状态投影
 */

#ifndef DCP_MASTER_JOB_ROUTE_JOB_COORDINATOR_H
#define DCP_MASTER_JOB_ROUTE_JOB_COORDINATOR_H

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <unordered_map>

#include <bthread/bthread.h>
#include <bthread/condition_variable.h>
#include <bthread/mutex.h>

#include "worker_control.pb.h"
#include "Scheduler/WorkerDirectory.h"

namespace dcp {

struct RouteJobDispatchResult
{
    dcp::v1::OperationCode code = dcp::v1::OPERATION_CODE_UNAVAILABLE;
    std::string message;
};

struct RouteJobStartResult
{
    dcp::v1::OperationCode code = dcp::v1::OPERATION_CODE_INTERNAL_ERROR;
    std::string message;
    std::string jobId;
};

struct RouteCalculationDispatchResult
{
    dcp::v1::OperationCode code = dcp::v1::OPERATION_CODE_UNAVAILABLE;
    std::string message;
    google::protobuf::Struct result;
};

using RouteCalculationResult = RouteCalculationDispatchResult;

/**
 * @brief 查询时向绑定 Worker 拉取 Job 最新状态的结果
 *
 * fetched=false 表示未能从 Worker 取到状态（通道不可用或 RPC 失败），调用方应保留原投影。
 */
struct RefreshTaskResult
{
    bool fetched = false;
    dcp::v1::JobState state = dcp::v1::JOB_STATE_UNSPECIFIED;
    std::uint32_t progressPercent = 0;
    google::protobuf::Struct result;
    std::string errorMessage;
};

using RefreshTaskFunction = std::function<RefreshTaskResult(const std::string& workerEndpoint,
                                                            const std::string& workerInstanceId,
                                                            const std::string& jobId)>;

struct MasterJobRecord
{
    std::string jobId;
    std::string routeKey;
    std::string workerEndpoint;
    std::string workerInstanceId;
    dcp::v1::JobState state = dcp::v1::JOB_STATE_PENDING;
    std::uint32_t progressPercent = 0;
    google::protobuf::Struct result;
    std::string errorMessage;
    std::uint64_t acceptedEventRevision = 0;
    std::chrono::steady_clock::time_point updatedAt;
};

struct JobEventApplyResult
{
    dcp::v1::OperationCode code = dcp::v1::OPERATION_CODE_INTERNAL_ERROR;
    std::string message;
    std::uint64_t acceptedRevision = 0;
};

/**
 * @brief 维护外部 Job、固定 Worker 绑定和 Worker 事件投影
 *
 * 新作业核心只使用 route_key，不读取旧 plugin_id 兼容元数据。
 */
class RouteJobCoordinator
{
public:
    using DispatchTaskFunction = std::function<RouteJobDispatchResult(const WorkerDispatchTarget&, const std::string&,
                                                                      const std::string&, const std::string&)>;
    using CalculateTaskFunction = std::function<RouteCalculationDispatchResult(const WorkerDispatchTarget&,
                                                                               const std::string&, const std::string&)>;

    /** @brief 构造 route_key 作业协调器并注入 Worker 调用边界 */
    RouteJobCoordinator(WorkerDirectory* workerDirectory, DispatchTaskFunction dispatchTask,
                        CalculateTaskFunction calculateTask = {},
                        RefreshTaskFunction refreshTask = {},
                        std::chrono::milliseconds sweepInterval = std::chrono::milliseconds(1000));
    /** @brief 停止后台扫描并释放协调器 */
    ~RouteJobCoordinator();

    RouteJobCoordinator(const RouteJobCoordinator&) = delete;
    RouteJobCoordinator& operator=(const RouteJobCoordinator&) = delete;

    /** @brief 创建异步 Job 并固定 Worker */
    RouteJobStartResult StartJob(const std::string& routeKey, const std::string& payloadJson);
    /** @brief 执行不创建 Job 的同步计算 */
    RouteCalculationResult Calculate(const std::string& routeKey, const std::string& payloadJson);
    /** @brief 查询 Master 保存的 Job 投影（非终态且陈旧时向绑定 Worker 刷新） */
    std::optional<MasterJobRecord> GetJob(const std::string& jobId);
    /** @brief 返回当前 Job 投影数量 */
    std::size_t JobCount() const;
    /** @brief 校验并应用 Worker 上报的 Job 事件 */
    JobEventApplyResult ApplyEvent(const dcp::v1::ReportJobEventRequest& request);
    /** @brief 将绑定指定 Worker 实例的未完成 Job 标记失败 */
    void FailJobsForWorker(const std::string& endpoint, const std::string& workerInstanceId,
                           const std::string& errorMessage);
    /** @brief 扫描已失效 Worker 并结束其绑定 Job */
    void SweepUnavailableWorkers();

    /** @brief 启动 Worker 可用性后台扫描 */
    void Start();
    /** @brief 停止 Worker 可用性后台扫描 */
    void Stop();

private:
    static bool IsTerminal(dcp::v1::JobState state);
    static bool IsValidTransition(dcp::v1::JobState current, dcp::v1::JobState next);
    static void* SweepRoutine(void* argument);
    void FailJob(const std::string& jobId, const std::string& errorMessage);

    WorkerDirectory* m_workerDirectory = nullptr;  ///< 借用 MasterApp/StandaloneApp 持有的路由表，不参与所有权
    DispatchTaskFunction m_dispatchTask;
    CalculateTaskFunction m_calculateTask;
    RefreshTaskFunction m_refreshTask;
    std::chrono::milliseconds m_sweepInterval;
    std::chrono::milliseconds m_refreshStaleThreshold{std::chrono::milliseconds(2000)};
    mutable bthread::Mutex m_mutex;
    std::unordered_map<std::string, MasterJobRecord> m_jobs;

    std::atomic<bool> m_running{false};
    bool m_sweepStarted = false;
    bthread_t m_sweepBthread{};
    bthread::Mutex m_waitMutex;
    bthread::ConditionVariable m_waitCondition;
};

}  // namespace dcp

#endif  // DCP_MASTER_JOB_ROUTE_JOB_COORDINATOR_H
