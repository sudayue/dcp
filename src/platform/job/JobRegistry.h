/** @brief Job 核心的同步与存储装配；发布完成后才提交成功元数据。 */
#ifndef DCP_PLATFORM_JOB_JOB_REGISTRY_H
#define DCP_PLATFORM_JOB_JOB_REGISTRY_H

#include <chrono>
#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <variant>

#include <bthread/condition_variable.h>
#include <bthread/mutex.h>

#include "JobOptions.h"
#include "JobResultStore.h"
#include "JobTable.h"
#include "TaskTypes.h"
#include "contracts/ExecutionState.h"
#include "transport/TaskExecution.h"

namespace dcp {
enum class JobResultCode
{
    kNotFound,
    kNotReady,
    kFailed,
    kExpired,
    kUnavailable,
    kStorageError
};
struct JobResultFailure
{
    JobResultCode code;
    std::string message;
};
using JobResultReadResult = std::variant<JobResultLease, JobResultFailure>;

enum class JobWaitCode
{
    kNotFound,
    kTimedOut,
    kInterrupted
};
struct JobWaitFailure
{
    JobWaitCode code;
    std::string message;
};
using JobWaitResult = std::variant<JobRecord, JobWaitFailure>;

class JobRegistry
{
public:
    /** @brief 借用最终文件存储至结果写入和 HTTP 读取尾部排空；不读取远端生产者。 */
    JobRegistry(JobRegistryOptions options, JobResultStore& store);
    /** @brief 接纳前原子预留元数据与输出容量；不解释业务字节，不保留完整输入。 */
    std::optional<ResultStoreFailure> CreatePendingJob(const std::string& jobId, const PreparedRootCall& prepared);
    bool RemovePendingJob(const std::string& jobId);
    bool MarkRunning(const std::string& jobId);
    bool UpdateProgress(const std::string& jobId, execution_contract::ExecutionProgress progress);
    /** @brief 只领取一次完成权；文件操作在表锁外，方法返回前拥有 outcome 的结果字节。 */
    bool CompleteJob(const std::string& jobId, execution_contract::ExecutionOutcome outcome);
    /** @brief 为已接纳根任务接收结果，复用最终文件预留；不领取业务终态完成权。 */
    std::variant<payload::PayloadReceiver, ResultStoreFailure> ReceiveResult(
        const std::string& jobId, PayloadEncoding schema, std::size_t bytes
    );
    /** @brief 完整本地结果提交；来自最终预留的文件不再复制，逻辑终态只提交一次。 */
    bool CompleteTask(const std::string& jobId, TaskOutcome outcome);
    bool FailPendingJob(const std::string& jobId);
    bool CancelJob(
        const std::string& jobId,
        execution_contract::ExecutionCode reason = execution_contract::ExecutionCode::kCancelled
    );
    std::optional<JobRecord> FindJob(const std::string& jobId) const;
    /**
     * @brief 等待逻辑终态；成功仅在完整结果发布并提交后可见，不等待实际执行退出。
     * @param deadline 真实 steady_clock 等待期限，不使用可注入的业务时钟。
     * @param stopRequested 锁外检查中断，检查间隔最多 100 毫秒；空回调表示不中断，异常视为中断。
     * @return 终态副本，或不存在、等待期限已到、中断；等待失败不取消 Job。
     */
    JobWaitResult WaitForCompletion(
        const std::string& jobId, JobTimePoint deadline, const std::function<bool()>& stopRequested
    );
    JobResultReadResult AcquireResult(const std::string& jobId);
    std::size_t JobCount() const;
    /** @brief 返回接纳时固定的根记录硬上限，结果写入尾部复用同一容量来源。 */
    std::size_t MaxAdmittedJobs() const noexcept { return m_maxAdmittedJobs; }
    JobSweepChange CleanupTerminalJobs();
    std::chrono::milliseconds ResultRetention() const noexcept;

private:
    mutable bthread::Mutex m_mutex;
    bthread::ConditionVariable m_changed;
    std::function<JobTimePoint()> m_clockNow;
    std::function<JobWallTimePoint()> m_wallClockNow;
    std::chrono::milliseconds m_resultRetention;
    const std::size_t m_maxAdmittedJobs;
    JobTable m_table;
    JobResultStore& m_store;
};
}  // namespace dcp

#endif  // DCP_PLATFORM_JOB_JOB_REGISTRY_H
