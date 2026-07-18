/**
 * @file JobRuntime.h
 * @brief 作业运行时管理头文件
 *
 * 管理 Job 的运行时状态（创建、查询、结果设置、淘汰、等待）。
 * 本模块只管理作业状态，不维护 Worker 拓扑。
 */

#ifndef DCP_MASTER_JOB_JOB_RUNTIME_H
#define DCP_MASTER_JOB_JOB_RUNTIME_H

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>

#include <bthread/bthread.h>
#include <bthread/condition_variable.h>
#include <bthread/mutex.h>

#include "Job/JobModel.h"
#include "MasterHttp.pb.h"
#include "plugin_runtime.pb.h"

namespace dcp {

inline constexpr std::size_t kDefaultRuntimeMaxCompletedJobs = 100;

using JobCompletionCallback =
    std::function<void(JobState, const dcp::plugin::v1::AlgorithmResult&, const std::string&)>;

/**
 * @brief 作业运行时管理器
 *
 * 管理作业全生命周期：创建、查询、完成、淘汰。
 * 内部使用 bthread_rwlock_t 保护并发访问，后台 bthread 定期淘汰过期作业。
 */
class JobRuntime
{
public:
    JobRuntime();
    ~JobRuntime();

    // ==================== Job 创建 ====================

    /**
     * @brief 创建异步作业（HTTP 入口）
     *
     * 分配 jobId，写入 m_jobMap，立即返回 jobId 给调用方。
     *
     * @param payloadJson 输入数据（JSON 格式）
     * @param[out] response 写入 jobId 和 kRunning 状态
     */
    void CreateJob(const std::string& payloadJson, dcp::v1::JobResponse* response);

    /**
     * @brief 创建同步作业（阻塞等待结果）
     *
     * 分配 jobId 后注册回调，阻塞直到作业完成或超时。
     * 回调在 CompleteJob 中触发，用于唤醒等待方。
     *
     * @param payloadJson 输入数据（JSON 格式）
     * @param[out] jobId 成功时返回作业 ID
     * @param callback 完成回调（接收状态、结果、消息）
     */
    void CreateJobSync(const std::string& payloadJson, std::string* jobId, JobCompletionCallback callback);

    // ==================== Job 查询 ====================

    /**
     * @brief 查询作业状态和结果
     *
     * @param jobId 作业 ID
     * @param[out] response 写入作业状态、进度、结果
     */
    void QueryJob(const std::string& jobId, dcp::v1::QueryJobResponse* response);

    // ==================== Job 完成 ====================

    /**
     * @brief 标记作业完成（由 JobDispatcher 回调调用）
     *
     * 更新作业状态为 kSuccess/kFailed，记录结果和完成时间。
     * 触发同步作业的 CompletionCallback。不执行淘汰（由后台线程负责）。
     *
     * @param jobId 作业 ID
     * @param result 算法执行结果
     * @param message 附加消息（失败时为错误描述）
     * @param success true 表示成功，false 表示失败
     */
    void CompleteJob(const std::string& jobId, const dcp::plugin::v1::AlgorithmResult& result,
                     const std::string& message, bool success);

    // ==================== 作业淘汰 ====================

    /**
     * @brief 设置已完成作业最大缓存数（0 表示不限制）
     * @param maxJobs 最大缓存数
     */
    void SetMaxCompletedJobs(size_t maxJobs);

    /**
     * @brief 设置已完成作业 TTL（毫秒）
     * @param ttlMs 存活时间，超时后由后台线程淘汰
     */
    void SetJobTtlMs(int64_t ttlMs);

    /// 获取已完成作业数量（供测试轮询用）
    size_t GetCompletedJobCount() const;

    /// 获取所有作业总数（运行中 + 已完成）
    size_t GetJobCount() const;

    /**
     * @brief 手动触发已完成作业淘汰（供测试用）
     *
     * 执行数量淘汰 + TTL 淘汰。正常运行时由后台 bthread 自动调用。
     */
    void EvictCompletedJobs();

private:
    struct JobRecord
    {
        std::string jobId;
        std::string payloadJson;
        JobState state = JobState::kRunning;
        std::string message;
        dcp::plugin::v1::AlgorithmResult result;
        int64_t completedAtMs = 0;
    };

    /// 数量淘汰：移除最老的已完成作业直到不超过上限（调用方须持写锁）
    void EvictCompletedJobsInternal();

    /// TTL 淘汰：移除所有已过期的作业（调用方须持写锁）
    void EvictExpiredJobsInternal(int64_t nowMs);

    /// 后台 TTL 淘汰线程入口（bthread，10 秒周期）
    static void* TtlEvictionRoutine(void* arg);

    // Job 存储
    mutable bthread_rwlock_t m_jobRwMutex;
    std::unordered_map<std::string, JobRecord> m_jobMap;
    size_t m_maxCompletedJobs = kDefaultRuntimeMaxCompletedJobs;
    std::deque<std::string> m_completedJobIds;

    // 同步作业完成回调
    bthread_mutex_t m_callbackMutex;
    std::unordered_map<std::string, JobCompletionCallback> m_completionCallbacks;

    // 后台 TTL 淘汰
    std::atomic<bool> m_ttlRunning{false};
    bool m_ttlStarted{false};                ///< TTL bthread 是否已启动（仅启动成功时置 true）
    bthread_t m_ttlBthread{};                ///< TTL bthread 句柄，析构时 join
    bthread::Mutex m_ttlWaitMutex;           ///< 保护停止通知与条件等待，避免丢失唤醒
    bthread::ConditionVariable m_ttlWaitCv;  ///< 析构时唤醒后台 TTL bthread
    int64_t m_jobTtlMs = 10 * 60 * 1000;     ///< 已完成作业存活时间（默认 10 分钟）
};

}  // namespace dcp

#endif  // DCP_MASTER_JOB_JOB_RUNTIME_H
