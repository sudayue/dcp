/**
 * @file JobTable.h
 * @brief Master 异步 Job 状态与结果预算注册表
 */

#ifndef DCP_MASTER_JOB_JOB_TABLE_H
#define DCP_MASTER_JOB_JOB_TABLE_H

#include <chrono>
#include <cstddef>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>

#include "JobTypes.h"

namespace dcp {

using JobTimePoint = std::chrono::steady_clock::time_point;

/**
 * @brief Job 终态保留与结果存储预算
 *
 * 保留内容总量的硬上界为：
 *
 *     maxTotalResultBytes + maxTerminalJobs × maxErrorMessageBytes
 *
 * 三项分别由 `StoreResult`/`ReclaimResultBudget`（结果字节）、
 * `EnforceTerminalCapacity`（终态条数，准入点强制）与 `TruncateErrorMessage`
 * （单条错误文本）保证。结果与错误使用**独立**计数，不互相淘汰：
 * 错误文本价值低于成功结果，不应因它而丢弃结果。
 *
 * @note `terminalRetention` 不是保留承诺：容量淘汰（数量与字节）会先于 TTL
 *   删除记录，查询方不得假定终态结果一定保留到 TTL 到期。
 */
struct JobTableOptions
{
    std::chrono::milliseconds terminalRetention{3600000};
    std::size_t maxTerminalJobs = 10000;
    std::size_t maxResultBytesPerJob = 8 * 1024 * 1024;
    std::size_t maxTotalResultBytes = 256 * 1024 * 1024;
    /// 单条错误文本上限：错误返回并不天然“小”，超限截断并计入独立错误预算
    std::size_t maxErrorMessageBytes = 4096;
    std::size_t cleanupBatchSize = 256;
};

/** @brief 维护 Master 本地异步 Job 生命周期 */
class JobTable
{
public:
    JobTable();
    explicit JobTable(JobTableOptions options);

    bool CreatePendingJob(const std::string& jobId, const std::string& routeKey, JobTimePoint now);
    bool RemovePendingJob(const std::string& jobId);
    bool MarkRunning(const std::string& jobId, JobTimePoint now);
    bool CompleteJob(const std::string& jobId, const execution_contract::ExecutionOutcome& outcome, JobTimePoint now);
    /** @brief 将 Pending 作业标记为派发失败；其他状态保持不变 */
    bool FailPendingJob(const std::string& jobId, const std::string& errorMessage, JobTimePoint now);
    std::optional<JobRecord> FindJob(const std::string& jobId) const;
    std::size_t JobCount() const;
    std::size_t CleanupTerminalJobs(JobTimePoint now);
    std::size_t TotalResultBytes() const;
    /** @brief 当前保留的错误文本字节总数 */
    std::size_t TotalErrorBytes() const;

private:
    using TerminalIndexKey = std::pair<std::chrono::steady_clock::time_point, std::string>;

    static bool IsTerminal(JobState state);
    /**
     * @brief 淘汰最旧的终态记录直至数量低于 maxTerminalJobs
     * @note 在准入点调用，使数量成为硬上限而不只是后台清扫目标；
     *   待完成的作业尚未终态，不在终态索引中，不会被误删
     */
    void EnforceTerminalCapacity();
    /**
     * @brief 将记录置为失败终态并保留机器可读执行码
     * @param code 执行结果码，写入 `record->executionCode`；与 errorMessage 分开保留，
     *   使文案调整不影响客户端逻辑
     */
    void FailRecord(JobRecord* record, execution_contract::ExecutionCode code, const std::string& errorMessage,
                    JobTimePoint now);
    void MarkTerminal(JobRecord* record, JobTimePoint now);
    bool StoreResult(JobRecord* record, const std::string& resultJson);
    bool ReclaimResultBudget(std::size_t requiredAdditionalBytes, const std::string& excludedJobId);
    void ClearResult(JobRecord* record);
    /** @brief 按上限截断错误文本，超限时追加固定后缀使调用方能识别文案不完整 */
    std::string TruncateErrorMessage(const std::string& errorMessage) const;
    /** @brief 写入错误文本并计入错误预算；先释放该记录原有占用 */
    void SetErrorMessage(JobRecord* record, const std::string& errorMessage);
    /** @brief 释放错误文本占用并清空字段 */
    void ReleaseErrorBytes(JobRecord* record);
    void RemoveJob(const std::string& jobId);

    JobTableOptions m_options;
    std::unordered_map<std::string, JobRecord> m_jobs;
    std::set<TerminalIndexKey> m_terminalJobs;
    std::size_t m_totalResultBytes = 0;
    /// 不变量：等于 m_jobs 内全部 JobRecord::errorMessage 长度之和
    std::size_t m_totalErrorBytes = 0;
};

}  // namespace dcp

#endif  // DCP_MASTER_JOB_JOB_TABLE_H
