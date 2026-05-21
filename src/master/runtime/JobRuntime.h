/**
 * @file JobRuntime.h
 * @brief 作业运行时管理头文件
 *
 * 统一管理 Job/Worker 的运行时状态，是 Master 核心调度组件。
 *
 * @section job_runtime_responsibilities 职责范围
 *
 * - Job 存储：内存存储，支持并发读写，支持已完成作业淘汰
 * - 状态转换：管理作业生命周期状态流转
 * - Worker 管理：注册、注销，workers.list 供 brpc file:// 命名服务使用
 * - 健康检查：完全由 BRPC /health 负责
 *
 * @section job_runtime_thread_safety 线程安全
 *
 * 使用 bthread_rwlock_t 实现读写锁，支持多读单写：
 * - 读操作（QueryJob、GetJobPayloadJson）：使用读锁
 * - 写操作（CreateJob、CompleteJob）：使用写锁
 *
 * @see dcp::MasterServiceImpl
 */

#ifndef DCP_MASTER_RUNTIME_JOB_RUNTIME_H
#define DCP_MASTER_RUNTIME_JOB_RUNTIME_H

#include <cstddef>
#include <cstdint>
#include <deque>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "bthread/bthread.h"
#include "model/JobModel.h"
#include "scheduler.pb.h"

namespace dcp {

/**
 * @enum JobState
 * @brief 作业状态枚举
 *
 * 统一表达作业全生命周期状态。
 */
enum class JobState {
    kRunning,   ///< 运行中
    kFailed,    ///< 失败
    kRef,       ///< 成功，result存文件路径
    kData       ///< 成功，result存原始数据
};

/**
 * @brief JobState 转字符串
 */
inline const char* JobStateToString(JobState state) {
    switch (state) {
        case JobState::kRunning: return "RUNNING";
        case JobState::kFailed: return "FAILED";
        case JobState::kRef: return "SUCCESS";
        case JobState::kData: return "SUCCESS";
        default: return "UNKNOWN";
    }
}

/**
 * @brief JobState 是否为成功状态
 */
inline bool IsJobSuccess(JobState state) {
    return state == JobState::kRef || state == JobState::kData;
}

/**
 * @brief JobState 是否为终态
 */
inline bool IsJobTerminal(JobState state) {
    return state == JobState::kFailed || state == JobState::kRef || state == JobState::kData;
}

/**
 * @class JobRuntime
 * @brief 作业运行时管理器
 *
 * 统一管理作业和 Worker 的运行时状态。
 * 作为 Master 的核心组件，负责状态存储和状态机驱动。
 *
 * @section job_runtime_lifecycle 生命周期
 *
 * 1. 构造：初始化读写锁和成员变量
 * 2. Init()：初始化 Worker 列表文件
 * 3. 运行：处理 Job/Worker 操作请求
 * 4. 析构：销毁锁
 *
 * @section job_runtime_eviction 作业淘汰
 *
 * 已完成作业（kFailed/kRef/kData）会记录到 FIFO 队列中。
 * 当队列长度超过 m_maxCompletedJobs 时，最早的已完成作业从内存中移除。
 * 被淘汰的作业通过 QueryJob 查询时返回 job_id not found。
 */
class JobRuntime {
public:
    /**
     * @brief 构造函数
     */
    JobRuntime();

    /**
     * @brief 析构函数
     */
    ~JobRuntime();

    /**
     * @brief 初始化
     *
     * 创建 Worker 列表文件和目录。
     *
     * @param workerListPath Worker 列表文件路径
     * @return true 初始化成功，false 初始化失败
     */
    bool Init(const std::string& workerListPath);

    // ==================== Job 操作 ====================
    /// @name Job 操作
    /// @{

    /**
     * @brief 创建作业
     *
     * 生成唯一的 jobId（UUID），创建 JobRecord 并立即置为 RUNNING。
     *
     * @param algorithm 算法名称
     * @param payload 算法载荷（JsonPayload 或算法特定 Request 打包在 Any 中）
     * @param[out] response 响应对象，包含 jobId 和状态
     */
    void CreateJob(const std::string& algorithm,
                   const std::string& payloadJson,
                   dcp::v1::SubmitJobResponse* response);

    std::string GetJobAlgorithm(const std::string& jobId) const;

    /**
     * @brief 汇总所有 Worker 支持的算法及对应的 Worker 数量
     * @return (算法名称, Worker 数量) 列表
     */
    std::vector<std::pair<std::string, int>> ListAlgorithms() const;

    /**
     * @brief 检查是否有 Worker 支持指定算法
     * @param algorithm 算法名称
     * @return true 表示至少有一个 Worker 支持该算法
     */
    bool HasAlgorithm(const std::string& algorithm) const;

    /**
     * @brief 获取某算法的 Worker 列表文件路径（供 MasterServiceImpl 初始化 Channel）
     * @param algorithm 算法名称
     * @return 列表文件路径，如 config/workers.bellhop-tl.list
     */
    std::string GetAlgorithmListPath(const std::string& algorithm) const;

    /**
     * @brief 查询作业状态
     *
     * 返回作业的详细状态信息，包括状态、结果和进度。
     *
     * @param jobId 作业 ID
     * @param[out] response 响应对象，包含作业详情
     */
    void QueryJob(const std::string& jobId, dcp::v1::QueryJobResponse* response);

    /**
     * @brief 获取作业载荷
     *
     * @param jobId 作业 ID
     * @return 载荷 Any 的指针，不存在返回 nullptr
     */
    const std::string* GetJobPayloadJson(const std::string& jobId) const;

    /**
     * @brief 设置作业结果
     *
     * 由 MasterService 在收到 Worker 响应后调用，更新作业状态和结果。
     *
     * @param jobId 作业 ID
     * @param state 作业终态（kFailed/kRef/kData）
     * @param result 算法结果（AlgorithmResult 打包在 Any 中）
     * @param message 结果消息或错误信息
     */
    void SetJobResult(const std::string& jobId,
                      JobState state,
                      const dcp::plugin::v1::AlgorithmResult& result,
                      const std::string& message);

    /// @}

    // ==================== 作业淘汰 ====================
    /// @name 作业淘汰
    /// @{

    /**
     * @brief 设置已完成作业保留上限
     *
     * 当已完成作业数量超过此上限时，最早的已完成作业将被淘汰。
     *
     * @param maxJobs 保留上限，0 表示不限制
     */
    void SetMaxCompletedJobs(size_t maxJobs);

    /**
     * @brief 获取已完成作业数量
     */
    size_t GetCompletedJobCount() const;

    /**
     * @brief 获取总作业数量
     */
    size_t GetJobCount() const;

    /**
     * @brief 手动触发已完成作业淘汰
     *
     * 清理超出 m_maxCompletedJobs 上限的最早已完成作业。
     * 在 SetJobResult 和 CleanupResults 时自动调用。
     */
    void EvictCompletedJobs();

    /// @}

    // ==================== 作业等待 ====================
    /// @name 作业等待
    /// @{

    /**
     * @brief 等待作业完成
     *
     * 阻塞当前 bthread 直到指定作业进入终态或超时。
     * 使用 bthread_cond_t 替代轮询，减少 CPU 开销。
     *
     * @param jobId 作业 ID
     * @param timeoutMs 超时时间（毫秒），0 表示立即返回
     * @return true 作业已完成，false 超时
     */
    bool WaitForJobCompletion(const std::string& jobId, int64_t timeoutMs);

    /// @}

    // ==================== Worker 操作 ====================
    /// @name Worker 操作
    /// @{

    /**
     * @brief 注册 Worker
     *
     * 将 Worker 添加到 workers.list 文件。
     * 如果 Worker 已存在，则视为 re-register 返回成功。
     *
     * @param request 注册请求，包含 endpoint
     * @param[out] response 响应对象
     */
    void RegisterWorker(const dcp::v1::RegisterWorkerRequest& request,
                        dcp::v1::RegisterWorkerResponse* response);

    /**
     * @brief 注销 Worker
     *
     * 从 workers.list 文件移除 Worker。
     *
     * @param request 注销请求
     * @param[out] response 响应对象
     */
    void UnregisterWorker(const dcp::v1::UnregisterWorkerRequest& request,
                          dcp::v1::UnregisterWorkerResponse* response);

    /**
     * @brief 获取注册的 Worker 数量
     */
    size_t GetWorkerCount() const;

    /// @}

private:
    /**
     * @struct JobRecord
     * @brief 作业记录
     *
     * 存储作业的运行时信息。
     */
    struct JobRecord {
        std::string jobId;                                   ///< 作业唯一标识（UUID）
        std::string algorithm;                               ///< 算法名称
        std::string payloadJson;                             ///< 算法载荷（JSON 原文）
        JobState state = JobState::kRunning;                 ///< 作业状态
        std::string message;                                 ///< 结果消息或错误信息
        dcp::plugin::v1::AlgorithmResult result;             ///< 算法结果
        int64_t completedAtMs = 0;                           ///< 完成时间戳（毫秒），0 表示未完成
    };

    // ==================== 内部方法 ====================

    // Worker 内部方法
    void AddWorkerToFile(const std::string& endpoint);    ///< 添加 Worker 到默认 workers.list
    bool RemoveWorkerFromFile(const std::string& endpoint); ///< 从默认 workers.list 移除
    std::vector<std::string> ReadWorkerEndpoints();       ///< 读取 Worker 列表
    void RewriteWorkerFile(const std::vector<std::string>& endpoints);  ///< 重写 Worker 文件

    // 按算法分文件路由
    void AddWorkerToAlgorithmFile(const std::string& algorithm, const std::string& endpoint);
    void RemoveWorkerFromAlgorithmFiles(const std::string& endpoint);

    /**
     * @brief 确保文件所在目录存在
     * @param filePath 文件路径
     * @return true 成功，false 失败
     */
    static bool EnsureDirectoryExists(const std::string& filePath);

    /** @brief 内部淘汰实现，须在 m_jobRwMutex 写锁下调用 */
    void EvictCompletedJobsInternal();

    // ==================== 成员变量 ====================

    // Job 存储
    mutable bthread_rwlock_t m_jobRwMutex;  ///< Job 读写锁
    std::unordered_map<std::string, JobRecord> m_jobMap;   ///< Job ID -> JobRecord

    // 已完成作业淘汰
    size_t m_maxCompletedJobs = 1000;       ///< 已完成作业保留上限，0 表示不限制
    std::deque<std::string> m_completedJobIds;  ///< 已完成作业 ID 的 FIFO 队列

    // 作业完成通知
    bthread_mutex_t m_waitMutex;            ///< 等待互斥锁
    bthread_cond_t m_waitCond;              ///< 等待条件变量
    std::unordered_set<std::string> m_completedJobSet;  ///< 已完成作业 ID 集合（快速查找）

    // Worker 列表文件
    std::string m_workerListPath;   ///< Worker 列表文件路径
    mutable bthread_mutex_t m_workerFileMutex;  ///< Worker 文件操作互斥锁

    // Worker 算法能力：endpoint -> supported algorithms
    std::unordered_map<std::string, std::vector<std::string>> m_workerAlgorithms;

};

}  // namespace dcp

#endif  // DCP_MASTER_RUNTIME_JOB_RUNTIME_H
