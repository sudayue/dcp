/**
 * @file JobRuntime.h
 * @brief 作业运行时管理头文件
 *
 * 统一管理 Job/Task/Worker 的运行时状态，包括：
 * - Job/Task 存储与状态转换
 * - Worker 注册、心跳、在线状态
 * - workers.list 文件管理（供 brpc file:// 命名服务使用）
 * - 过期任务扫描与回收
 *
 * 时间单位统一为秒。
 */

#ifndef DCP_MANAGER_RUNTIME_JOB_RUNTIME_H
#define DCP_MANAGER_RUNTIME_JOB_RUNTIME_H

#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <set>
#include <shared_mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "bthread/bthread.h"
#include "bthread/unstable.h"
#include "policy/RetryPolicy.h"
#include "model/JobModel.h"
#include "scheduler.pb.h"

namespace dcp {

/**
 * @class JobRuntime
 * @brief 作业运行时管理器
 *
 * 统一管理作业、任务、Worker 的运行时状态。
 */
class JobRuntime {
public:
    /**
     * @brief 构造函数
     * @param nowSecProvider 当前时间秒回调（用于测试注入）
     */
    explicit JobRuntime(const std::function<uint64_t()>& nowSecProvider = {});

    /**
     * @brief 析构函数
     */
    ~JobRuntime();

    /**
     * @brief 初始化
     * @param workerListPath Worker 列表文件路径
     * @return 是否成功
     */
    bool Init(const std::string& workerListPath);

    // ==================== Job/Task 操作 ====================

    /**
     * @brief 创建作业及关联任务
     */
    void CreateJob(const std::string& requestId,
                   const std::vector<std::string>& shardPayloads,
                   dcp::v1::SubmitJobResponse* response);

    /**
     * @brief 查询作业状态
     */
    void QueryJob(const std::string& jobId, dcp::v1::QueryJobResponse* response);

    /**
     * @brief 取消作业
     */
    void CancelJob(const std::string& jobId, dcp::v1::CancelJobResponse* response);

    /**
     * @brief 将任务设为 RUNNING 状态
     */
    void SetTaskRunning(const std::string& taskId);

    /**
     * @brief 获取任务的 payload JSON
     * @param taskId 任务 ID
     * @return payload JSON 字符串，如果任务不存在返回空字符串
     */
    std::string GetTaskPayload(const std::string& taskId) const;

    /**
     * @brief 上报任务执行结果
     */
    void ReportTaskResult(const dcp::v1::ReportResultRequest& request,
                          dcp::v1::ReportResultResponse* response);

    // ==================== Worker 操作 ====================

    /**
     * @brief 注册 Worker
     */
    void RegisterWorker(const dcp::v1::RegisterWorkerRequest& request,
                        dcp::v1::RegisterWorkerResponse* response);

    /**
     * @brief 处理 Worker 心跳
     */
    void Heartbeat(const dcp::v1::HeartbeatRequest& request,
                   dcp::v1::HeartbeatResponse* response);

    /**
     * @brief 注销 Worker
     */
    void UnregisterWorker(const dcp::v1::UnregisterWorkerRequest& request,
                          dcp::v1::UnregisterWorkerResponse* response);

    /**
     * @brief 查询 Worker 快照
     */
    bool QueryWorker(const std::string& endpoint, WorkerSnapshot* out);

    /**
     * @brief 获取在线 Worker 快照列表
     */
    std::vector<WorkerSnapshot> GetOnlineWorkerSnapshots();

    // ==================== 配置 ====================

    /**
     * @brief 设置重试策略
     */
    void SetRetryPolicy(const RetryPolicy& policy);

    /**
     * @brief 获取心跳超时（秒）
     */
    uint32_t GetHeartbeatTimeoutSec() const { return m_heartbeatTimeoutSec; }

    /**
     * @brief 获取租约超时（秒）
     */
    uint32_t GetLeaseTimeoutSec() const { return m_leaseTimeoutSec; }

private:
    // ==================== 内部类型 ====================

    struct TaskRecord {
        std::string taskId;
        std::string jobId;
        std::string algorithm;
        std::string payloadRef;
        std::string payloadJson;
        std::string leasedWorkerId;
        TaskStatus status = TaskStatus::kPending;
        uint32_t attempt = 0;
        int errorCode = 0;
        std::string resultRef;
        std::string message;
        uint64_t leaseDeadlineSec = 0;
        uint32_t maxRetry = 5;
        uint64_t nextRetryTimeSec = 0;
        std::set<std::pair<std::string, uint32_t>> reportedAttempts;
    };

    struct JobRecord {
        std::string jobId;
        std::string requestId;
        JobStatus status = JobStatus::kPending;
        int taskTotal = 0;
        int taskSuccess = 0;
        int taskFailed = 0;
        int taskCanceled = 0;
        std::string resultRef;
        std::vector<std::string> taskIds;
    };

    struct WorkerRecord {
        std::string endpoint;
        bool online = false;
        uint32_t runningTaskCount = 0;
        uint32_t idleSlotCount = 0;
        uint64_t lastHeartbeatSec = 0;
    };

    // ==================== 内部方法 ====================

    static uint64_t DefaultNowSec();
    void StartBackgroundScan();
    void StopBackgroundScan();
    static void OnScanTimerWrapper(void* arg);
    void ScheduleNextScan();
    void DoBackgroundScan();

    // Job/Task 内部方法
    std::string GenerateJobIdLocked();
    std::string GenerateTaskIdLocked();
    void RecalculateJobLocked(const std::string& jobId);
    void RemovePendingTasksByJobIdLocked(const std::string& jobId);
    void RecoverExpiredTasksLocked();
    void SetTaskRunningLocked(const std::string& taskId);

    // Worker 内部方法
    void AddWorkerToFile(const std::string& endpoint);
    void RemoveWorkerFromFile(const std::string& endpoint);
    std::vector<std::string> ReadWorkerEndpoints();
    void RewriteWorkerFile(const std::vector<std::string>& endpoints);
    std::vector<std::string> GetOfflineWorkerEndpointsLocked();
    bool IsWorkerOnlineLocked(const std::string& endpoint);
    WorkerSnapshot ToWorkerSnapshotLocked(const WorkerRecord& worker) const;

    static bool EnsureDirectoryExists(const std::string& filePath);

    // ==================== 成员变量 ====================

    // 时间回调
    std::function<uint64_t()> m_nowSecProvider;

    // 配置（时间单位：秒）
    uint32_t m_heartbeatTimeoutSec = 15;
    uint32_t m_leaseTimeoutSec = 60;
    uint32_t m_cleanupIntervalSec = 5;

    // Job/Task 存储
    mutable std::shared_mutex m_jobRwMutex;
    std::unordered_map<std::string, JobRecord> m_jobMap;
    std::unordered_map<std::string, TaskRecord> m_taskMap;
    std::deque<std::string> m_pendingTaskQueue;
    RetryPolicy m_retryPolicy;

    // Worker 存储
    mutable std::shared_mutex m_workerRwMutex;
    std::unordered_map<std::string, WorkerRecord> m_workerMap;

    // Worker 列表文件
    std::string m_workerListPath;
    std::mutex m_workerFileMutex;

    // 后台扫描
    std::atomic<bool> m_running{false};
    bthread_timer_t m_scanTimerId{0};
};

}  // namespace dcp

#endif  // DCP_MANAGER_RUNTIME_JOB_RUNTIME_H
