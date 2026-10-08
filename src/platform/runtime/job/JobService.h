/** @brief 通过有界异步 Job 执行精确发布；成功结果独立读取。 */
#ifndef DCP_PLATFORM_RUNTIME_JOB_JOB_SERVICE_H
#define DCP_PLATFORM_RUNTIME_JOB_JOB_SERVICE_H

#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <string>

#include <bthread/bthread.h>
#include <bthread/condition_variable.h>
#include <bthread/mutex.h>

#include "JobExecutionPort.h"
#include "JobExecutor.h"
#include "JobOptions.h"
#include "JobRegistry.h"
#include "runtime/node/WorkerService.h"

namespace dcp {
struct JobStartResult
{
    JobStartCode code = JobStartCode::kInternalError;
    std::string message;
    std::string jobId;
    std::chrono::milliseconds resultRetention{0};
};
using JobIdGenerator = std::function<std::string()>;

class JobService
{
public:
    JobService(
        JobRegistry& jobs, WorkerService& workers, JobExecutionPort execution, JobServiceOptions options = {},
        JobIdGenerator idGenerator = {}
    );
    ~JobService();
    JobService(const JobService&) = delete;
    JobService& operator=(const JobService&) = delete;
    /** @brief 预留输出与元数据后接纳拥有输入的任务；不重试执行，requestId 不表示幂等。 */
    JobStartResult StartJob(execution_contract::ExecutionInvocation invocation, JobTimePoint deadline);
    std::optional<JobRecord> GetJob(const std::string& jobId);
    /** @brief 幂等取消整树，保留已终态；未知Job返回空，实际执行退出另行收敛。 */
    std::optional<JobRecord> CancelJob(const std::string& jobId);
    JobResultReadResult GetResult(const std::string& jobId);
    std::size_t JobCount() const;
    TaskCoordinatorSnapshot TaskSnapshot() const;
    data::DataStatistics DataSnapshot() const;
    bool Start();
    /** @brief 停止新增派发，锁外取消排队项；已在途任务由完成通知收敛。 */
    void Close();
    /** @brief 等待在途 RPC、文件写入和完成闭包排空；禁止从这些完成闭包内调用。 */
    void Stop();

private:
    class ResultWriter;
    class AdmissionGuard;
    enum class State
    {
        kStopped,
        kStarting,
        kRunning,
        kClosing,
        kClosed,
        kDraining
    };
    void Dispatch(
        execution_contract::ExecutionInvocation invocation, JobTimePoint deadline,
        execution_contract::ExecutionDone done
    );
    static void* SweepRoutine(void* argument);
    JobRegistry& m_jobRegistry;
    WorkerService& m_workerService;
    JobExecutionPort m_executionPort;
    JobServiceOptions m_options;
    JobIdGenerator m_jobIdGenerator;
    JobExecutor m_executor;
    std::unique_ptr<ResultWriter> m_resultWriter;
    mutable bthread::Mutex m_mutex;
    bthread::ConditionVariable m_condition;
    State m_state = State::kStopped;
    bthread_t m_sweepBthread{};
};
}  // namespace dcp

#endif  // DCP_PLATFORM_RUNTIME_JOB_JOB_SERVICE_H
