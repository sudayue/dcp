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
#include <utility>
#include <vector>

#include "JobTypes.h"

namespace dcp {
struct JobTableOptions
{
    /// 失败终态元数据的保留期限，不控制实际执行资源。
    std::chrono::milliseconds failureRetention{60000};
    /// 成功终态元数据的保留期限，不承诺正文留存。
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
    /** @brief 从 Pending/Running 原子提交已校验结果；既有终态或不匹配的接纳代次拒绝提交。 */
    bool CompleteJob(
        const std::string& jobId, JobCompletion completion, JobTimePoint now, std::string_view expectedToken = {}
    );
    bool FailPendingJob(const std::string& jobId, JobTimePoint now);
    /** @brief 仅按取消、超时或停止终止 Pending/Running，既有终态保持原样。 */
    bool CancelJob(
        const std::string& jobId, JobTimePoint now,
        execution_contract::ExecutionCode reason = execution_contract::ExecutionCode::kCancelled
    );
    /** @brief 无分配核对当前接纳代次；expectedToken 为空时仅检查记录存在。 */
    bool MatchesJob(const std::string& jobId, std::string_view expectedToken) const noexcept;
    std::optional<JobRecord> FindJob(const std::string& jobId) const;
    std::size_t JobCount() const;
    /** @brief 有界终止截止任务并清理终态元数据；返回应释放的结果代次，不管理正文资源。 */
    JobSweepChange Sweep(JobTimePoint now);

private:
    using IndexKey = std::pair<JobTimePoint, std::string>;
    void CommitTerminal(JobRecord record, JobCompletion completion, JobTimePoint now);
    /** @brief 取消和超时按待派发或已运行推导执行事实；业务完成使用回执自带事实。 */
    static execution_contract::ExecutionFact TerminationFact(const JobRecord& record);
    JobTableOptions m_options;
    std::unordered_map<std::string, JobRecord> m_jobs;
    std::set<IndexKey> m_deadlines;
    std::set<IndexKey> m_terminal;
};
}  // namespace dcp

#endif  // DCP_PLATFORM_JOB_JOB_TABLE_H
