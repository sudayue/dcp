/**
 * @file JobRuntime.h
 * @brief 作业运行时管理头文件
 *
 * 管理 Job 的运行时状态（创建、查询、结果设置、淘汰、等待）。
 * Worker 注册由 MasterServiceImpl 直接通过 WorkerRegistry 管理。
 */

#ifndef DCP_MASTER_RUNTIME_JOB_RUNTIME_H
#define DCP_MASTER_RUNTIME_JOB_RUNTIME_H

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>

#include "bthread/bthread.h"
#include "config/AppConfig.h"
#include "JobModel.h"
#include "plugin_runtime.pb.h"
#include "scheduler.pb.h"

namespace dcp {

using JobCompletionCallback = std::function<void(
    JobState, const dcp::plugin::v1::AlgorithmResult&, const std::string&)>;

class JobRuntime {
public:
    JobRuntime();
    ~JobRuntime();

    // ==================== Job 创建 ====================

    void CreateJob(const std::string& algorithm,
                   const std::string& payloadJson,
                   dcp::v1::JobResponse* response);

    void CreateJobSync(const std::string& algorithm,
                       const std::string& payloadJson,
                       std::string* jobId,
                       JobCompletionCallback callback);

    // ==================== Job 查询 ====================

    void QueryJob(const std::string& jobId, dcp::v1::QueryJobResponse* response);

    // ==================== Job 完成 ====================

    void CompleteJob(const std::string& jobId,
                     const dcp::plugin::v1::AlgorithmResult& result,
                     const std::string& message,
                     bool success);

    // ==================== 作业淘汰 ====================

    void SetMaxCompletedJobs(size_t maxJobs);
    void SetJobTtlMs(int64_t ttlMs);
    size_t GetCompletedJobCount() const;
    size_t GetJobCount() const;
    void EvictCompletedJobs();

private:
    struct JobRecord {
        std::string jobId;
        std::string algorithm;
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

    /// 后台 TTL 淘汰线程入口（bthread，10 分钟周期）
    static void* TtlEvictionRoutine(void* arg);

    // Job 存储
    mutable bthread_rwlock_t m_jobRwMutex;
    std::unordered_map<std::string, JobRecord> m_jobMap;
    size_t m_maxCompletedJobs = kDefaultMaxCompletedJobs;
    std::deque<std::string> m_completedJobIds;

    // 同步作业完成回调
    bthread_mutex_t m_callbackMutex;
    std::unordered_map<std::string, JobCompletionCallback> m_completionCallbacks;

    // 后台 TTL 淘汰
    std::atomic<bool> m_ttlRunning{false};
    int64_t m_jobTtlMs = 10 * 60 * 1000;  ///< 已完成作业存活时间（默认 10 分钟）
};

}  // namespace dcp

#endif  // DCP_MASTER_RUNTIME_JOB_RUNTIME_H
