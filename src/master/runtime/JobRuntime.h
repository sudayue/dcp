/**
 * @file JobRuntime.h
 * @brief 作业运行时管理头文件
 *
 * 统一管理 Job/Worker 的运行时状态，是 Master 核心调度组件。
 *
 * @section job_runtime_responsibilities 职责范围
 *
 * - Job 存储：内存存储，支持并发读写
 * - 状态转换：管理作业生命周期状态流转
 * - Worker 管理：注册、注销，workers.list 供 brpc file:// 命名服务使用
 * - 健康检查：完全由 BRPC /health 负责
 *
 * @section job_runtime_thread_safety 线程安全
 *
 * 使用 bthread_rwlock_t 实现读写锁，支持多读单写：
 * - 读操作（QueryJob、GetJobPayload）：使用读锁
 * - 写操作（CreateJob、CompleteJob）：使用写锁
 *
 * @see dcp::MasterService
 */

#ifndef DCP_MASTER_RUNTIME_JOB_RUNTIME_H
#define DCP_MASTER_RUNTIME_JOB_RUNTIME_H

#include <cstdint>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "bthread/bthread.h"
#include "model/JobModel.h"
#include "scheduler.pb.h"

namespace dcp {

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
     * @param payload 作业输入 JSON
     * @param[out] response 响应对象，包含 jobId 和状态
     */
    void CreateJob(const std::string& algorithm,
                   const std::string& payload,
                   dcp::v1::SubmitJobResponse* response);

    std::string GetJobAlgorithm(const std::string& jobId) const;

    /**
     * @brief 汇总所有 Worker 支持的算法及对应的 Worker 数量
     * @return (算法名称, Worker 数量) 列表
     */
    std::vector<std::pair<std::string, int>> ListAlgorithms() const;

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

    std::string GetJobPayload(const std::string& jobId) const;

    /**
     * @brief 完成作业并推进状态机
     *
     * 由 MasterService 在收到 Worker 响应后调用，更新作业状态。
     *
     * @param jobId 作业 ID
     * @param success 是否成功
     * @param resultRef 结果文件引用路径
     * @param message 结果消息或错误信息
     */
    void CompleteJob(const std::string& jobId,
                     bool success,
                     const std::string& resultRef,
                     const std::string& message);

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

    /// @}

private:
    /**
     * @struct JobRecord
     * @brief 作业记录
     *
     * 存储作业的运行时信息。
     */
    struct JobRecord {
        std::string jobId;       ///< 作业唯一标识（UUID）
        std::string algorithm;   ///< 算法名称
        std::string payloadJson; ///< 输入 JSON
        JobStatus status = JobStatus::kRunning;  ///< 作业状态
        int errorCode = 0;       ///< 错误码，0 表示无错误
        std::string resultRef;   ///< 结果文件路径
        std::string message;     ///< 结果消息或错误信息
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

    // ==================== 成员变量 ====================

    // Job 存储
    mutable bthread_rwlock_t m_jobRwMutex;  ///< Job 读写锁
    std::unordered_map<std::string, JobRecord> m_jobMap;   ///< Job ID -> JobRecord

    // Worker 列表文件
    std::string m_workerListPath;   ///< Worker 列表文件路径
    mutable bthread_mutex_t m_workerFileMutex;  ///< Worker 文件操作互斥锁

    // Worker 算法能力：endpoint -> supported algorithms
    std::unordered_map<std::string, std::vector<std::string>> m_workerAlgorithms;

};

}  // namespace dcp

#endif  // DCP_MASTER_RUNTIME_JOB_RUNTIME_H
