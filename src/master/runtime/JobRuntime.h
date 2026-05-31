/**
 * @file JobRuntime.h
 * @brief 作业运行时管理头文件
 *
 * 管理 Job 的运行时状态（创建、查询、结果设置、淘汰、等待）。
 * Worker 注册由 MasterServiceImpl 直接通过 WorkerRegistry 管理。
 */

#ifndef DCP_MASTER_RUNTIME_JOB_RUNTIME_H
#define DCP_MASTER_RUNTIME_JOB_RUNTIME_H

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>

#include "bthread/bthread.h"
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

    bool Init();

    // ==================== Job 创建 ====================

    void CreateJob(const std::string& algorithm,
                   const std::string& payloadJson,
                   dcp::v1::JobResponse* response);

    void CreateJobSync(const std::string& algorithm,
                       const std::string& payloadJson,
                       std::string* jobId,
                       JobCompletionCallback callback);

    // ==================== Job 查询 ====================

    std::string GetJobAlgorithm(const std::string& jobId) const;

    void QueryJob(const std::string& jobId, dcp::v1::QueryJobResponse* response);
    const std::string* GetJobPayloadJson(const std::string& jobId) const;

    // ==================== Job 完成 ====================

    void CompleteJob(const std::string& jobId,
                     const dcp::plugin::v1::AlgorithmResult& result,
                     const std::string& message,
                     bool success);

    // ==================== 作业淘汰 ====================

    void SetMaxCompletedJobs(size_t maxJobs);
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

    void EvictCompletedJobsInternal();

    // Job 存储
    mutable bthread_rwlock_t m_jobRwMutex;
    std::unordered_map<std::string, JobRecord> m_jobMap;
    size_t m_maxCompletedJobs = 100;
    std::deque<std::string> m_completedJobIds;

    // 同步作业完成回调
    bthread_mutex_t m_callbackMutex;
    std::unordered_map<std::string, JobCompletionCallback> m_completionCallbacks;
};

}  // namespace dcp

#endif  // DCP_MASTER_RUNTIME_JOB_RUNTIME_H
