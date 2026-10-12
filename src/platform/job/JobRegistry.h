/** @brief Job 核心的同步与存储装配；发布完成后才提交成功元数据。 */
#ifndef DCP_PLATFORM_JOB_JOB_REGISTRY_H
#define DCP_PLATFORM_JOB_JOB_REGISTRY_H

#include <chrono>
#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <variant>

#include <bthread/mutex.h>

#include "JobOptions.h"
#include "JobResultStore.h"
#include "JobTable.h"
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

class JobRegistry
{
public:
    /** @brief 借用最终文件存储至结果写入和 HTTP 读取尾部排空；不读取远端生产者。 */
    JobRegistry(JobRegistryOptions options, JobResultStore& store);
    /** @brief 接纳前原子预留元数据与输出容量；不解释业务字节，不保留完整输入。 */
    std::optional<ResultStoreFailure> CreatePendingJob(
        const std::string& jobId, const execution_contract::ExecutionCall& invocation,
        const PayloadEncoding& expectedOutputEncoding, JobTimePoint deadline
    );
    bool RemovePendingJob(const std::string& jobId);
    bool MarkRunning(const std::string& jobId);
    bool UpdateProgress(const std::string& jobId, execution_contract::ExecutionProgress progress);
    /** @brief 只领取一次完成权；文件操作在表锁外，方法返回前拥有 outcome 的结果字节。 */
    bool CompleteJob(const std::string& jobId, execution_contract::ExecutionOutcome outcome);
    /** @brief 为已接纳根任务接收结果，复用最终文件预留；不领取业务终态完成权。 */
    std::variant<payload::PayloadReceiver, ResultStoreFailure> ReceiveResult(
        const std::string& jobId, PayloadEncoding schema, std::size_t bytes, std::string_view expectedSha256
    );
    /** @brief 完整本地结果提交；来自最终预留的文件不再复制，逻辑终态只提交一次。 */
    bool CompleteTask(const std::string& jobId, TaskOutcome outcome);
    bool FailPendingJob(const std::string& jobId);
    bool CancelJob(const std::string& jobId);
    std::optional<JobRecord> FindJob(const std::string& jobId) const;
    JobResultReadResult AcquireResult(const std::string& jobId);
    std::size_t JobCount() const;
    JobSweepChange CleanupTerminalJobs();
    std::chrono::milliseconds ResultRetention() const noexcept;

private:
    bool CompleteResult(
        const std::string& jobId, TaskReport outcome, std::optional<JobResultMetadata> metadata,
        const std::function<bool(JobTimePoint, std::string&)>& publish
    );
    mutable bthread::Mutex m_mutex;
    std::function<JobTimePoint()> m_clockNow;
    std::function<JobWallTimePoint()> m_wallClockNow;
    std::chrono::milliseconds m_resultRetention;
    JobTable m_table;
    JobResultStore& m_store;
};
}  // namespace dcp

#endif  // DCP_PLATFORM_JOB_JOB_REGISTRY_H
