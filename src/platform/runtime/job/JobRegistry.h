/** @brief Job 核心的同步与存储装配；发布完成后才提交成功元数据。 */
#ifndef DCP_PLATFORM_RUNTIME_JOB_JOB_REGISTRY_H
#define DCP_PLATFORM_RUNTIME_JOB_JOB_REGISTRY_H

#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <variant>

#include <bthread/mutex.h>

#include "JobOptions.h"
#include "JobResultStore.h"
#include "common/Data/runtime/DataReadLease.h"
#include "core/job/JobTable.h"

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
    using ResultReader =
        std::function<data::DataReadResult(const data::DataReference&, JobTimePoint, std::function<bool()>)>;
    /** @brief 借用 store；读取端口返回拥有租约，所有结果写入与读取尾部排空后方可释放依赖。 */
    JobRegistry(JobRegistryOptions options, JobResultStore& store, ResultReader readResult = {});
    /** @brief 接纳前原子预留元数据与输出容量；不解释业务字节，不保留完整输入。 */
    std::optional<ResultStoreFailure> CreatePendingJob(
        const std::string& jobId, const execution_contract::ExecutionInvocation& invocation,
        const PayloadSchema& expectedOutput, JobTimePoint deadline
    );
    bool RemovePendingJob(const std::string& jobId);
    bool MarkRunning(const std::string& jobId);
    bool UpdateProgress(const std::string& jobId, execution_contract::ExecutionProgress progress);
    /** @brief 只领取一次完成权；文件操作在表锁外，方法返回前拥有 outcome 的结果字节。 */
    bool CompleteJob(const std::string& jobId, execution_contract::ExecutionOutcome outcome);
    bool FailPendingJob(const std::string& jobId);
    bool CancelJob(const std::string& jobId);
    std::optional<JobRecord> FindJob(const std::string& jobId) const;
    JobResultReadResult AcquireResult(const std::string& jobId);
    std::size_t JobCount() const;
    JobSweepChange CleanupTerminalJobs();
    std::chrono::milliseconds ResultRetention() const noexcept;

private:
    bool PublishResult(
        const std::string& jobId, const execution_contract::ExecutionPayload& payload, JobTimePoint deadline,
        std::string& error
    );
    mutable bthread::Mutex m_mutex;
    std::function<JobTimePoint()> m_clockNow;
    std::function<JobWallTimePoint()> m_wallClockNow;
    std::chrono::milliseconds m_resultRetention;
    JobTable m_table;
    JobResultStore& m_store;
    ResultReader m_readResult;
};
}  // namespace dcp

#endif  // DCP_PLATFORM_RUNTIME_JOB_JOB_REGISTRY_H
