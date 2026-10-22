/** @brief 纯标准库 Job 状态及元数据保留；时钟、锁、文件和线程均由外围管理。 */
#ifndef DCP_PLATFORM_JOB_JOB_TABLE_H
#define DCP_PLATFORM_JOB_JOB_TABLE_H

#include <chrono>
#include <cstddef>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "JobTypes.h"

namespace dcp {
struct JobTableOptions
{
    std::chrono::milliseconds failureRetention{60000};
    std::chrono::milliseconds tombstoneRetention{60000};
    std::size_t maxAdmittedJobs = 10000;
    /// 错误消息和诊断分别限制字节长度。
    std::size_t maxErrorMessageSize = 4096;
    std::size_t maxDiagnosticSize = 64 * 1024;
    std::size_t cleanupBatchSize = 256;
};
struct JobSweepChange
{
    std::vector<std::string> releaseResults;
    std::vector<std::pair<std::string, std::string>> releaseTokens;
    std::size_t removedRecords = 0;
    std::size_t timedOutJobs = 0;
    std::vector<std::string> timedOutJobIds;
};
class JobTable
{
public:
    explicit JobTable(JobTableOptions options);
    /** @brief 原子预留元数据名额；容量不足时不淘汰尚在保留期内的终态。 */
    bool CreatePendingJob(
        const std::string& jobId, const PreparedRootCall& prepared, JobTimePoint now, std::string resultToken = {}
    );
    bool RemovePendingJob(const std::string& jobId);
    bool MarkRunning(const std::string& jobId, JobTimePoint now);
    /** @brief 原子领取唯一完成权并冻结无正文证据；缺失、已发布或已终态返回空。 */
    std::optional<JobRecord> BeginCompletion(const std::string& jobId, TaskReport evidence);
    /** @brief 提交完整发布结果；成功摘要须匹配证据，且提供存储已固定的绝对到期时间。 */
    bool CompleteJob(
        const std::string& jobId, JobCompletion completion, JobTimePoint now,
        std::optional<JobResultExpiry> resultExpiry = std::nullopt, std::string_view expectedToken = {}
    );
    bool FailPendingJob(const std::string& jobId, JobTimePoint now);
    /** @brief 仅按取消、超时或停止终止非终态；Publishing 同样受约束，既有终态保持原样。 */
    bool CancelJob(
        const std::string& jobId, JobTimePoint now,
        execution_contract::ExecutionCode reason = execution_contract::ExecutionCode::kCancelled
    );
    std::optional<JobRecord> FindJob(const std::string& jobId, JobUtcTimePoint utcNow) const;
    std::size_t JobCount() const;
    /** @brief 有界清理截止任务、成功结果与墓碑；返回应释放的存储引用，不执行文件操作。 */
    JobSweepChange Sweep(JobTimePoint now, JobUtcTimePoint utcNow);

private:
    using IndexKey = std::pair<JobTimePoint, std::string>;
    void CommitTerminal(
        JobRecord record, JobCompletion completion, JobTimePoint now,
        std::optional<JobResultExpiry> resultExpiry = std::nullopt
    );
    /** @brief 各终止入口共用证据规则；业务结果与实际执行排空仍是不同事实。 */
    static execution_contract::ExecutionFact TerminationFact(const JobRecord& record);
    JobTableOptions m_options;
    std::unordered_map<std::string, JobRecord> m_jobs;
    std::set<IndexKey> m_deadlines;
    std::set<IndexKey> m_terminal;
    std::set<std::pair<JobUtcTimePoint, std::string>> m_results;
};
}  // namespace dcp

#endif  // DCP_PLATFORM_JOB_JOB_TABLE_H
