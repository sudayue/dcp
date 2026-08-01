/**
 * @file JobRegistry.h
 * @brief Master Job 投影与并发不变量
 *
 * 不依赖任何 Proto 头文件，所有结果以 JSON 字符串存储。
 */

#ifndef DCP_MASTER_JOB_JOB_REGISTRY_H
#define DCP_MASTER_JOB_JOB_REGISTRY_H

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

#include <bthread/mutex.h>

#include "Worker/WorkerSessionTypes.h"

namespace dcp {

// ==================== Job 状态与记录类型 ====================

/** @brief Master 内部 Job 状态枚举 */
enum class JobState
{
    kPending,
    kRunning,
    kSucceeded,
    kFailed,
};

/** @brief Master 保存的外部 Job 状态投影 */
struct JobRecord
{
    std::string jobId;
    std::string routeKey;
    std::string workerEndpoint;
    std::string workerInstanceId;
    JobState state = JobState::kPending;
    std::uint32_t progressPercent = 0;
    std::string resultJson;
    std::string errorMessage;
    std::uint64_t acceptedEventRevision = 0;
    std::chrono::steady_clock::time_point updatedAt;
    std::optional<std::chrono::steady_clock::time_point> finishedAt;
};

/** @brief Worker 上报的 Job 状态事件（Proto 无关） */
struct WorkerJobEvent
{
    std::string endpoint;
    std::string workerInstanceId;
    std::string jobId;
    std::uint64_t revision = 0;
    JobState state = JobState::kPending;
    std::uint32_t progressPercent = 0;
    std::string resultJson;
    std::string errorMessage;
};

/** @brief Worker 刷新拉取的结果（Proto 无关） */
struct JobRefreshData
{
    bool fetched = false;
    JobState state = JobState::kPending;
    std::uint32_t progressPercent = 0;
    std::string resultJson;
    std::string errorMessage;
};

/** @brief Job 事件应用结果码 */
enum class JobEventCode
{
    kOk,
    kNotFound,
    kInvalidArgument,
    kAlreadyExists,
    kUnavailable,
    kInternalError,
};

/** @brief Worker JobEvent 应用结果 */
struct JobEventApplyResult
{
    JobEventCode code = JobEventCode::kInternalError;
    std::string message;
    std::uint64_t acceptedRevision = 0;
};

// ==================== JobRegistry 配置与实现 ====================

using JobRegistryClockNow = std::function<std::chrono::steady_clock::time_point()>;

/** @brief Job 投影保留与结果存储预算 */
struct JobRegistryOptions
{
    std::chrono::milliseconds terminalRetention{3600000};
    std::size_t maxTerminalJobs = 10000;
    std::size_t maxResultBytesPerJob = 8 * 1024 * 1024;
    std::size_t maxTotalResultBytes = 256 * 1024 * 1024;
    std::size_t cleanupBatchSize = 256;
    JobRegistryClockNow clockNow = []() { return std::chrono::steady_clock::now(); };
};

/** @brief 在单一临界区维护 Job 绑定、状态、progress 和 event revision */
class JobRegistry
{
public:
    /** @brief 使用生产默认保留策略构造注册表 */
    JobRegistry();

    /**
     * @brief 使用指定保留策略构造注册表
     * @param options 终态保留、结果预算、清理批次和单调时钟配置
     */
    explicit JobRegistry(JobRegistryOptions options);

    /** @brief 创建与固定 Worker 绑定的 PENDING Job */
    bool CreatePendingJob(const JobRecord& record);

    /** @brief 创建不带 Worker 绑定的 FAILED Job */
    bool CreateFailedJob(const std::string& jobId, const std::string& routeKey, const std::string& errorMessage);

    /** @brief 返回 Job 投影副本 */
    std::optional<JobRecord> FindJob(const std::string& jobId) const;

    /** @brief 按固定顺序校验并原子应用 Worker 事件 */
    JobEventApplyResult ApplyWorkerEvent(const WorkerJobEvent& event, bool workerAvailable);

    /** @brief 将主动拉取的 Worker 快照应用到非终态 Job */
    bool ApplyWorkerRefresh(const std::string& jobId, const WorkerDispatchTarget& worker,
                            const JobRefreshData& refreshData);

    /** @brief 在分发失败时结束尚未终态的 Job */
    bool ApplyDispatchFailure(const std::string& jobId, const std::string& errorMessage);

    /** @brief 结束绑定单个 Worker 会话的所有非终态 Job */
    std::size_t FailJobsForWorker(const std::string& endpoint, const std::string& workerInstanceId,
                                  const std::string& errorMessage);

    /** @brief 列出非终态 Job 绑定的唯一 Worker 会话 */
    WorkerSessionSet ListActiveWorkerSessions() const;

    /** @brief 一次扫描结束绑定失效 Worker 会话的 Job */
    std::size_t FailJobsForWorkers(const WorkerSessionSet& unavailableWorkers, const std::string& errorMessage);

    /** @brief 列出全部非终态 Job 副本 */
    std::vector<JobRecord> ListActiveJobs() const;

    /** @brief 返回当前 Job 投影总数 */
    std::size_t JobCount() const;

    /**
     * @brief 按保留期、数量与总字节预算批量清理最旧终态 Job
     * @return 本次实际删除的终态 Job 数量
     */
    std::size_t CleanupTerminalJobs();

    /**
     * @brief 返回当前保存的结果总字节数，供验证与监控使用
     * @return 所有已存储 JSON 结果的字节总数
     */
    std::size_t TotalResultBytes() const;

private:
    using TerminalIndexKey = std::pair<std::chrono::steady_clock::time_point, std::string>;

    static bool IsTerminal(JobState state);
    static bool IsValidTransition(JobState currentState, JobState nextState);
    /**
     * @brief 将非终态记录转换为失败并首次登记完成时间
     * @param record 待转换的 Job 记录
     * @param errorMessage 失败原因；为空时使用默认分发失败原因
     */
    void FailRecord(JobRecord* record, const std::string& errorMessage);
    /**
     * @brief 首次为终态记录设置完成时间并加入终态索引
     * @param record 待索引的 Job 记录
     */
    void MarkTerminalLocked(JobRecord* record);
    /**
     * @brief 在硬预算内原子替换 Job 结果
     * @param record 当前 Job 记录
     * @param resultJson 新结果 JSON 字符串
     * @return 结果符合单 Job 与总字节预算时返回 true
     */
    bool StoreResultLocked(JobRecord* record, const std::string& resultJson);
    /**
     * @brief 淘汰最旧终态 Job，为结果写入同步回收总字节预算
     * @param requiredAdditionalBytes 本次写入所需增量字节
     * @param excludedJobId 不得淘汰的当前 Job ID
     * @return 已获得足够预算时返回 true
     */
    bool ReclaimResultBudgetLocked(std::size_t requiredAdditionalBytes, const std::string& excludedJobId);
    /**
     * @brief 清空结果并同步扣减总字节计数
     * @param record 待清空结果的 Job 记录
     */
    void ClearResultLocked(JobRecord* record);
    /**
     * @brief 从主表、终态索引和结果字节计数中一致删除 Job
     * @param jobId 待删除 Job ID
     */
    void RemoveJobLocked(const std::string& jobId);

    mutable bthread::Mutex m_mutex;
    JobRegistryOptions m_options;
    std::unordered_map<std::string, JobRecord> m_jobs;
    std::set<TerminalIndexKey> m_terminalJobs;
    std::size_t m_totalResultBytes = 0;
};

}  // namespace dcp

#endif  // DCP_MASTER_JOB_JOB_REGISTRY_H
