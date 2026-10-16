/** @brief 纯标准库 Job 状态及元数据保留；时钟、锁、文件和线程均由外围管理。 */
#ifndef DCP_PLATFORM_JOB_JOB_TABLE_H
#define DCP_PLATFORM_JOB_JOB_TABLE_H

#include <chrono>
#include <cstddef>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

#include "JobTypes.h"
#include "contracts/ExecutionCall.h"
#include "contracts/ExecutionState.h"

namespace dcp {
struct JobTableOptions
{
    /// 装配提供正值（Platform 固定为一小时）；接纳时冻结，从成功发布开始计时。
    std::chrono::milliseconds resultRetention{0};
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
        const std::string& jobId, const execution_contract::ExecutionCall& invocation,
        const PayloadEncoding& expectedOutputEncoding, JobTimePoint deadline, JobTimePoint now, JobWallTimePoint wallNow
    );
    bool RemovePendingJob(const std::string& jobId);
    bool MarkRunning(const std::string& jobId, JobTimePoint now, JobWallTimePoint wallNow);
    /** @brief 保存一份有界业务进度；不接纳Publishing/终态，也不允许业务宣称最终发布完成。 */
    bool UpdateProgress(
        const std::string& jobId, execution_contract::ExecutionProgress progress, JobWallTimePoint wallNow
    );
    /** @brief 领取唯一完成权；发布期间仍受期限约束；返回有限记录副本，缺失或已终态返回空。 */
    std::optional<JobRecord> BeginCompletion(const std::string& jobId, JobWallTimePoint wallNow);
    /** @brief 发布完成后提交终态；只接纳已领取完成权的记录，不保留 outcome 的大载荷。 */
    bool CompleteJob(
        const std::string& jobId, const execution_contract::ExecutionOutcome& outcome,
        std::optional<JobResultMetadata> result, JobFailureStage stage, JobTimePoint now, JobWallTimePoint wallNow
    );
    /** @brief 提交完整交付报告与存储元数据，值目标不接收或保管正文。 */
    bool CompleteJob(
        const std::string& jobId, const TaskReport& report, std::optional<JobResultMetadata> result,
        JobFailureStage stage, JobTimePoint now, JobWallTimePoint wallNow
    );
    bool FailPendingJob(const std::string& jobId, JobTimePoint now, JobWallTimePoint wallNow);
    /** @brief 仅按取消、超时或停止终止非终态；Publishing 同样受约束，既有终态保持原样。 */
    bool CancelJob(
        const std::string& jobId, JobTimePoint now, JobWallTimePoint wallNow,
        execution_contract::ExecutionCode reason = execution_contract::ExecutionCode::kCancelled
    );
    std::optional<JobRecord> FindJob(const std::string& jobId, JobTimePoint now) const;
    std::size_t JobCount() const;
    /** @brief 有界清理截止任务、成功结果与墓碑；返回应释放的存储引用，不执行文件操作。 */
    JobSweepChange Sweep(JobTimePoint now, JobWallTimePoint wallNow);

private:
    using IndexKey = std::pair<JobTimePoint, std::string>;
    void CommitTerminal(
        JobRecord record, const TaskReport& outcome, std::optional<JobResultMetadata> result, JobFailureStage stage,
        JobTimePoint now, JobWallTimePoint wallNow
    );
    JobTableOptions m_options;
    std::unordered_map<std::string, JobRecord> m_jobs;
    std::set<IndexKey> m_deadlines;
    std::set<IndexKey> m_terminal;
};
}  // namespace dcp

#endif  // DCP_PLATFORM_JOB_JOB_TABLE_H
