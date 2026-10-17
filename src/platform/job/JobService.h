/** @brief 通过有界异步 Job 执行精确发布；成功结果独立读取。 */
#ifndef DCP_PLATFORM_JOB_JOB_SERVICE_H
#define DCP_PLATFORM_JOB_JOB_SERVICE_H

#include <chrono>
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
#include "TaskCoordinator.h"
#include "contracts/ExecutionCall.h"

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
        JobRegistry& jobs, TaskCoordinator& coordinator, JobServiceOptions options = {}, JobIdGenerator idGenerator = {}
    );
    ~JobService();
    JobService(const JobService&) = delete;
    JobService& operator=(const JobService&) = delete;
    /** @brief 预留输出与元数据后接纳拥有输入的任务；不重试执行，requestId 不表示幂等。 */
    JobStartResult StartJob(PreparedRootCall prepared);
    std::optional<JobRecord> GetJob(const std::string& jobId);
    /** @brief 按取消、超时或停止原因终止整树，保留已终态；未知 Job 返回空，实际退出另行收敛。 */
    std::optional<JobRecord> CancelJob(
        const std::string& jobId,
        execution_contract::ExecutionCode reason = execution_contract::ExecutionCode::kCancelled
    );
    /** @brief 有界等待完整发布后的逻辑终态；中断检查在锁外，等待失败不自动取消任务。 */
    JobWaitResult WaitForCompletion(
        const std::string& jobId, JobTimePoint deadline, const std::function<bool()>& stopRequested
    );
    JobResultReadResult GetResult(const std::string& jobId);
    std::size_t JobCount() const;
    bool Start();
    /** @brief 节点目录或可用执行容量变化后合并唤醒待调度队列。 */
    void NotifyCapacityChanged();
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
    bool Dispatch(const std::string& jobId, payload::Payload& input, TaskDone done);
    static void* SweepRoutine(void* argument);
    JobRegistry& m_jobRegistry;
    TaskCoordinator& m_coordinator;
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

#endif  // DCP_PLATFORM_JOB_JOB_SERVICE_H
