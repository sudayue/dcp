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

    RouteJobCoordinator(WorkerDirectory& workerDirectory, DispatchTaskFunction dispatchTask,
                        CalculateTaskFunction calculateTask = {},
                        std::chrono::milliseconds sweepInterval = std::chrono::milliseconds(1000));
    ~RouteJobCoordinator();

    RouteJobCoordinator(const RouteJobCoordinator&) = delete;
    RouteJobCoordinator& operator=(const RouteJobCoordinator&) = delete;

    RouteJobStartResult StartJob(const std::string& routeKey, const std::string& payloadJson);
    RouteCalculationResult Calculate(const std::string& routeKey, const std::string& payloadJson);
    std::optional<MasterJobRecord> GetJob(const std::string& jobId) const;
    std::size_t JobCount() const;
    JobEventApplyResult ApplyEvent(const dcp::v1::ReportJobEventRequest& request);
    void FailJobsForWorker(const std::string& endpoint, const std::string& workerInstanceId,
                           const std::string& errorMessage);
    void SweepUnavailableWorkers();

    void Start();
    void Stop();

private:
    static bool IsTerminal(dcp::v1::JobState state);
    static bool IsValidTransition(dcp::v1::JobState current, dcp::v1::JobState next);
    static void* SweepRoutine(void* argument);
    void FailJob(const std::string& jobId, const std::string& errorMessage);

    WorkerDirectory& m_workerDirectory;
    DispatchTaskFunction m_dispatchTask;
    CalculateTaskFunction m_calculateTask;
    std::chrono::milliseconds m_sweepInterval;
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
