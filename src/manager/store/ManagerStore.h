/**
 * @file ManagerStore.h
 * @brief Manager 作业/任务存储头文件
 *
 * 纯内存存储，不解析 JSON，不分片。所有公有方法线程安全（内部加锁）。
 * 分片逻辑由 ManagerService 负责，Store 只接收预分片后的负载列表。
 *
 * @see dcp::LeaseManager
 * @see dcp::ManagerService
 */

#ifndef DCP_MANAGER_STORE_MANAGER_STORE_H
#define DCP_MANAGER_STORE_MANAGER_STORE_H

#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <shared_mutex>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

#include "core/RetryPolicy.h"
#include "model/JobModel.h"
#include "scheduler.pb.h"

namespace dcp {

/**
 * @class ManagerStore
 * @brief Manager 作业/任务状态存储
 *
 * 纯存储层：负责作业和任务的 CRUD、状态机、租约管理。
 * 不包含 JSON 解析、分片策略等业务逻辑。
 */
class ManagerStore {
    friend class LeaseManager;
public:
    /**
     * @brief 构造函数
     * @param nowMsProvider 当前时间毫秒回调
     */
    explicit ManagerStore(const std::function<uint64_t()>& nowMsProvider);

    // ==================== 作业/任务 CRUD ====================

    /**
     * @brief 创建作业及关联任务
     * @param requestId 请求 ID
     * @param shardPayloads 预分片后的负载列表（每个元素为 JSON 字符串）
     * @param response 输出响应
     */
    void CreateJob(const std::string& requestId,
                   const std::vector<std::string>& shardPayloads,
                   dcp::v1::SubmitJobResponse* response);

    /**
     * @brief 查询作业状态
     * @param jobId 作业 ID
     * @param response 输出响应
     */
    void QueryJob(const std::string& jobId,
                  dcp::v1::QueryJobResponse* response);

    /**
     * @brief 取消作业
     * @param jobId 作业 ID
     * @param response 输出响应
     */
    void CancelJob(const std::string& jobId,
                   dcp::v1::CancelJobResponse* response);

    /**
     * @brief 将任务设为 RUNNING 状态
     * @param taskId 任务 ID
     */
    void SetTaskRunning(const std::string& taskId);

    /**
     * @brief 上报任务执行结果
     * @param request 结果上报请求
     * @param response 结果上报响应
     */
    void ReportTaskResult(const dcp::v1::ReportResultRequest& request,
                          dcp::v1::ReportResultResponse* response);

    // ==================== 租约 ====================

    /**
     * @brief 回收过期任务（由 LeaseManager 调用）
     * @param nowMs 当前时间毫秒
     */
    void RecoverExpiredTasks(uint64_t nowMs);

    /**
     * @brief 设置任务租约超时
     * @param leaseTimeoutMs 租约超时毫秒数
     */
    void SetLeaseTimeoutMs(uint64_t leaseTimeoutMs);

    /**
     * @brief 设置重试策略
     * @param policy 重试策略
     */
    void SetRetryPolicy(const RetryPolicy& policy);

private:
    /**
     * @brief 任务记录
     */
    struct TaskRecord {
        std::string taskId;           ///< 任务 ID
        std::string jobId;            ///< 作业 ID
        std::string algorithm;        ///< 算法类型
        std::string payloadRef;       ///< 负载引用
        std::string payloadJson;      ///< 负载 JSON
        std::string leasedWorkerId;   ///< 租用该任务的 Worker ID
        TaskStatus status;            ///< 任务状态
        uint32_t attempt;             ///< 当前尝试次数
        int errorCode;                ///< 错误码
        std::string resultRef;        ///< 结果引用
        std::string message;          ///< 消息
        uint64_t leaseDeadlineMs = 0; ///< 租约截止时间
        uint32_t maxRetry = 5;        ///< 最大重试次数
        uint64_t nextRetryTimeMs = 0; ///< 下次重试时间
        std::set<std::pair<std::string, uint32_t>> reportedAttempts; ///< 已上报的尝试
    };

    /**
     * @brief 作业记录
     */
    struct JobRecord {
        std::string jobId;            ///< 作业 ID
        std::string requestId;        ///< 请求 ID
        JobStatus status;             ///< 作业状态
        int taskTotal;                ///< 任务总数
        int taskSuccess;              ///< 成功任务数
        int taskFailed;               ///< 失败任务数
        int taskCanceled;             ///< 已取消任务数
        std::string resultRef;        ///< 结果引用
        std::vector<std::string> taskIds; ///< 任务 ID 列表
    };

    std::string GenerateJobIdLocked();   ///< 生成作业 ID（需持锁）
    std::string GenerateTaskIdLocked();  ///< 生成任务 ID（需持锁）
    void RecalculateJobLocked(const std::string& jobId);  ///< 重新计算作业统计（需持锁）
    void RemovePendingTasksByJobIdLocked(const std::string& jobId);  ///< 移除作业的待处理任务（需持锁）

    std::function<uint64_t()> m_nowMsProvider;  ///< 当前时间回调
    mutable std::shared_mutex m_rwMutex;        ///< 读写锁

    std::unordered_map<std::string, JobRecord> m_jobMap;   ///< 作业映射
    std::unordered_map<std::string, TaskRecord> m_taskMap; ///< 任务映射
    std::deque<std::string> m_pendingTaskQueue;            ///< 待处理任务队列

    uint64_t m_leaseTimeoutMs = 60000;  ///< 租约超时（毫秒）
    RetryPolicy m_retryPolicy;           ///< 重试策略
};

}  // namespace dcp

#endif  // DCP_MANAGER_STORE_MANAGER_STORE_H
