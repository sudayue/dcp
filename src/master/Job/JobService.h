/** @brief Master 计算与 Job 的统一异步编排 */
#ifndef DCP_MASTER_JOB_JOB_SERVICE_H
#define DCP_MASTER_JOB_JOB_SERVICE_H

#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <string>

#include <bthread/bthread.h>
#include <bthread/condition_variable.h>
#include <bthread/mutex.h>

#include "JobExecutor.h"
#include "JobOptions.h"
#include "JobRegistry.h"
#include "Worker/WorkerService.h"

namespace dcp {
struct RouteJobStartResult
{
    JobStartCode code = JobStartCode::kInternalError;
    std::string message;
    std::string jobId;
};
using MasterJobRecord = JobRecord;
using JobIdGenerator = std::function<std::string()>;

/** @brief 统一派发、容量预留和终态处理；Stop 等待所有完成闭包清理 */
class JobService
{
public:
    JobService(JobRegistry& jobRegistry, WorkerService& workerService, JobExecutionPort executionPort,
               JobServiceOptions options = {}, JobIdGenerator jobIdGenerator = {});
    ~JobService();
    JobService(const JobService&) = delete;
    JobService& operator=(const JobService&) = delete;
    RouteJobStartResult StartJob(const std::string& routeKey, const std::string& payloadJson);
    /** @brief 非阻塞发起直接计算，done 不得为空，允许立即完成 */
    void CalculateAsync(execution_contract::ExecutionCommand command, execution_contract::ExecutionDone done);
    std::optional<MasterJobRecord> GetJob(const std::string& jobId);
    std::size_t JobCount() const;
    bool Start();
    /** @brief 关闭准入并取消排队项，保留在途计算所依赖的对象 */
    void Close();
    /** @brief 安全排空；超过诊断阈值只记录日志，继续等待 */
    void Stop();
    std::size_t InflightCalculationCount() const;

private:
    struct Calculation;
    enum class State
    {
        kStopped,
        kStarting,
        kRunning,
        kClosing,
        kClosed,
        kDraining
    };
    void ReleaseCalculation();
    void Dispatch(execution_contract::ExecutionCommand command, execution_contract::ExecutionDone done);
    static void* SweepRoutine(void* argument);

    JobRegistry& m_jobRegistry;
    WorkerService& m_workerService;
    JobExecutionPort m_executionPort;
    JobServiceOptions m_options;
    JobIdGenerator m_jobIdGenerator;
    JobExecutor m_executor;
    mutable bthread::Mutex m_mutex;
    bthread::ConditionVariable m_condition;
    State m_state = State::kStopped;
    std::size_t m_inflightCalculations = 0;
    bthread_t m_sweepBthread{};
};
}  // namespace dcp
#endif
