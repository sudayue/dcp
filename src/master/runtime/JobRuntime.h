/**
 * @file JobRuntime.h
 * @brief 作业运行时管理头文件
 *
 * 统一管理 Job 的运行时状态。Worker 注册委托给 WorkerRegistry。
 */

#ifndef DCP_MASTER_RUNTIME_JOB_RUNTIME_H
#define DCP_MASTER_RUNTIME_JOB_RUNTIME_H

#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "bthread/bthread.h"
#include "model/JobModel.h"
#include "scheduler.pb.h"

namespace dcp {

class WorkerRegistry;

enum class JobState {
    kRunning,
    kFailed,
    kRef,
    kData
};

inline const char* JobStateToString(JobState state) {
    switch (state) {
        case JobState::kRunning: return "RUNNING";
        case JobState::kFailed: return "FAILED";
        case JobState::kRef: return "SUCCESS";
        case JobState::kData: return "SUCCESS";
        default: return "UNKNOWN";
    }
}

inline bool IsJobSuccess(JobState state) {
    return state == JobState::kRef || state == JobState::kData;
}

inline bool IsJobTerminal(JobState state) {
    return state == JobState::kFailed || state == JobState::kRef || state == JobState::kData;
}

class JobRuntime {
public:
    JobRuntime();
    ~JobRuntime();

    bool Init(const std::string& workerListPath);

    /**
     * @brief 设置 Worker 注册表（必须，替代文件操作）
     */
    void SetWorkerRegistry(WorkerRegistry* registry) { m_workerRegistry = registry; }
    WorkerRegistry* GetWorkerRegistry() const { return m_workerRegistry; }

    // ==================== Job 操作 ====================

    void CreateJob(const std::string& algorithm,
                   const std::string& payloadJson,
                   dcp::v1::SubmitJobResponse* response);

    std::string GetJobAlgorithm(const std::string& jobId) const;
    std::vector<std::pair<std::string, int>> ListAlgorithms() const;
    bool HasAlgorithm(const std::string& algorithm) const;

    void QueryJob(const std::string& jobId, dcp::v1::QueryJobResponse* response);
    const std::string* GetJobPayloadJson(const std::string& jobId) const;

    void SetJobResult(const std::string& jobId,
                      JobState state,
                      const dcp::plugin::v1::AlgorithmResult& result,
                      const std::string& message);

    // ==================== 作业淘汰 ====================

    void SetMaxCompletedJobs(size_t maxJobs);
    size_t GetCompletedJobCount() const;
    size_t GetJobCount() const;
    void EvictCompletedJobs();

    // ==================== 作业等待 ====================

    bool WaitForJobCompletion(const std::string& jobId, int64_t timeoutMs);

    // ==================== Worker 操作（委托给 WorkerRegistry）====================

    void RegisterWorker(const dcp::v1::RegisterWorkerRequest& request,
                        dcp::v1::RegisterWorkerResponse* response);

    void UnregisterWorker(const dcp::v1::UnregisterWorkerRequest& request,
                          dcp::v1::UnregisterWorkerResponse* response);

    size_t GetWorkerCount() const;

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
    size_t m_maxCompletedJobs = 1000;
    std::deque<std::string> m_completedJobIds;

    // 作业完成通知
    bthread_mutex_t m_waitMutex;
    bthread_cond_t m_waitCond;
    std::unordered_set<std::string> m_completedJobSet;

    // Worker 注册表（非拥有指针，生命周期由 MasterServiceImpl 管理）
    WorkerRegistry* m_workerRegistry = nullptr;
    // 默认注册表（仅当外部未注入时自动创建，JobRuntime 拥有所有权）
    std::unique_ptr<WorkerRegistry> m_defaultRegistry;
    std::string m_workerListPath;
};

}  // namespace dcp

#endif  // DCP_MASTER_RUNTIME_JOB_RUNTIME_H
