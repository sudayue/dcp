/** @brief Job 同步状态与内存结果交接；成功正文只移动领取一次，不持久留存。 */
#ifndef DCP_PLATFORM_JOB_JOB_REGISTRY_H
#define DCP_PLATFORM_JOB_JOB_REGISTRY_H

#include <chrono>
#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <variant>

#include <bthread/condition_variable.h>
#include <bthread/mutex.h>

#include "JobOptions.h"
#include "JobResult.h"
#include "JobTable.h"
#include "transport/TaskExecution.h"

namespace dcp {
enum class JobResultCode
{
    kNotFound,
    kNotReady,
    kFailed
};
struct JobResultFailure
{
    JobResultCode code;
    std::string message;
};
using JobResultReadResult = std::variant<JobResult, JobResultFailure>;
/** @brief 尚未移交消费者的完整冷热结果；发送中的正文由消费者保有到真实发送尾部。 */
struct JobResultSnapshot
{
    std::size_t size = 0;
    std::size_t entries = 0;
    JobResultResourceSnapshot resources;
};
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

enum class JobAdmissionCode
{
    kInvalidArgument,
    kDuplicate,
    kCapacity
};
struct JobAdmissionFailure
{
    JobAdmissionCode code;
    std::string message;
};
class JobRegistry
{
public:
    explicit JobRegistry(JobRegistryOptions options);
    /** @brief 原子接纳元数据及一次结果接收责任。 */
    std::optional<JobAdmissionFailure> CreatePendingJob(const std::string& jobId, const PreparedRootCall& prepared);
    bool RemovePendingJob(const std::string& jobId);
    bool MarkRunning(const std::string& jobId, std::string_view expectedToken = {});
    /** @brief 按实际长度建立完整结果接收器；每代只接收一次，取消后的接收不能恢复 Job。 */
    JobResultReceive ReceiveResult(
        const std::string& jobId, PayloadEncoding encoding, std::size_t bytes, std::string_view expectedToken = {}
    );
    /** @brief 核对完整结果及回执，原子发布拥有正文的成功；不执行文件或索引操作。 */
    /** @brief 接收工厂须捕获此所有者，覆盖取消后仍存活的接收缓冲；旧代正常缺失。 */
    std::shared_ptr<JobResultReservation> ResultReservation(const std::string& jobId, std::string_view token) const;
    void OpenResults();
    void CloseResults();
    bool CompleteTask(const std::string& jobId, TaskOutcome outcome, std::string_view expectedToken = {});
    bool FailPendingJob(const std::string& jobId, std::string_view expectedToken = {});
    bool CancelJob(
        const std::string& jobId,
        execution_contract::ExecutionCode reason = execution_contract::ExecutionCode::kCancelled,
        std::string_view expectedToken = {}
    );
    std::optional<JobRecord> FindJob(const std::string& jobId) const;
    /** @brief 等待完整结果或失败；中断回调在锁外调用，等待失败不自动取消任务。 */
    JobWaitResult WaitForCompletion(
        const std::string& jobId, JobTimePoint deadline, const std::function<bool()>& stopRequested,
        std::string_view expectedToken = {}
    );
    /** @brief 只移动领取一次正文；移交后 Registry 不再持有正文。 */
    JobResultReadResult AcquireResult(const std::string& jobId, std::string_view expectedToken = {});
    /** @brief 同步调用已退出时放弃尚未移交的结果；真实接收者仍保有自身资源至退出。 */
    void ReleaseResult(const std::string& jobId, std::string_view expectedToken = {});
    JobResultSnapshot ResultSnapshot() const;
    std::size_t JobCount() const;
    JobSweepChange CleanupTerminalJobs();

private:
    enum class ResultPhase
    {
        kAwaiting,
        kReceiving
    };
    mutable bthread::Mutex m_mutex;
    bthread::ConditionVariable m_changed;
    std::function<JobTimePoint()> m_clockNow;
    JobTable m_table;
    JobResultResources m_resultResources;
    struct ResultEntry
    {
        std::shared_ptr<JobResultReservation> reservation;
        std::variant<ResultPhase, payload::Payload> value;
    };
    // 接纳时建立空槽；接收只领取一次，成功后替换为正文，领取或终止时删除。
    // 与 JobTable 的状态及 resultToken 始终受同一把锁保护。
    std::unordered_map<std::string, ResultEntry> m_results;
};
}  // namespace dcp

#endif  // DCP_PLATFORM_JOB_JOB_REGISTRY_H
