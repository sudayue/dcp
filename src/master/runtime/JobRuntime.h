/**
 * @file JobRuntime.h
 * @brief 作业运行时管理头文件
 *
 * 统一管理 Job/Task/Worker 的运行时状态，是 Master 核心调度组件。
 *
 * @section job_runtime_responsibilities 职责范围
 *
 * - Job/Task 存储：内存存储，支持并发读写
 * - 状态转换：管理任务生命周期状态流转
 * - Worker 管理：注册、注销，workers.list 供 brpc file:// 命名服务使用
 * - 健康检查：完全由 BRPC /health 负责
 *
 * @section job_runtime_thread_safety 线程安全
 *
 * 使用 bthread_rwlock_t 实现读写锁，支持多读单写：
 * - 读操作（QueryJob、GetTaskPayload）：使用读锁
 * - 写操作（CreateJob、CompleteTask、CancelJob）：使用写锁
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
#include "registry/AlgorithmRegistry.h"
#include "policy/MergePolicy.h"
#include "scheduler.pb.h"

namespace dcp {

/**
 * @class JobRuntime
 * @brief 作业运行时管理器
 *
 * 统一管理作业、任务、Worker 的运行时状态。
 * 作为 Master 的核心组件，负责状态存储和状态机驱动。
 *
 * @section job_runtime_lifecycle 生命周期
 *
 * 1. 构造：初始化读写锁和成员变量
 * 2. Init()：初始化 Worker 列表文件
 * 3. 运行：处理 Job/Task/Worker 操作请求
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

    /**
     * @brief 设置算法元数据注册表（用于 merge 策略查询）
     * @param registry 注册表指针，生命周期由调用方（MasterApp）管理
     */
    void SetAlgorithmRegistry(AlgorithmRegistry* registry) { m_algorithmRegistry = registry; }

    // ==================== Job/Task 操作 ====================
    /// @name Job/Task 操作
    /// @{

    /**
     * @brief 创建作业及关联任务
     *
     * 生成唯一的 jobId 和 taskId（UUID），创建 JobRecord 和 TaskRecord，
     * 将任务状态初始化为 PENDING。
     *
     * @param algorithm 算法名称
     * @param shardPayloads 分片后的 payload 列表，每个元素对应一个任务
     * @param shardKeys 各分片的参数标识列表（如 "freq100_depth10"），与 shardPayloads 一一对应
     * @param[out] response 响应对象，包含 jobId 和状态
     */
    void CreateJob(const std::string& algorithm,
                   const std::vector<std::string>& shardPayloads,
                   const std::vector<std::string>& shardKeys,
                   dcp::v1::SubmitJobResponse* response);

    /**
     * @brief 获取任务的算法名称
     * @param taskId 任务 ID
     * @return 算法名称，任务不存在时返回空字符串
     */
    std::string GetTaskAlgorithm(const std::string& taskId) const;

    /**
     * @brief 获取任务的分片参数标识
     * @param taskId 任务 ID
     * @return 分片标识字符串，任务不存在时返回空字符串
     */
    std::string GetTaskShardKey(const std::string& taskId) const;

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
     * 返回作业的详细状态信息，包括任务列表和进度。
     *
     * @param jobId 作业 ID
     * @param[out] response 响应对象，包含作业详情
     */
    void QueryJob(const std::string& jobId, dcp::v1::QueryJobResponse* response);

    /**
     * @brief 取消作业
     *
     * 将作业状态设为 CANCELING，将 PENDING 任务设为 CANCELED，
     * 将 RUNNING 任务设为 CANCELING（等待 Worker 确认）。
     *
 * @param jobId 作业 ID
     * @param[out] response 响应对象，包含取消结果
     */
    void CancelJob(const std::string& jobId, dcp::v1::CancelJobResponse* response);

    /**
     * @brief 将任务设为 RUNNING 状态
     *
     * 由 MasterService 在任务分发前调用，同时将作业状态设为 RUNNING。
     *
     * @param taskId 任务 ID
     */
    void SetTaskRunning(const std::string& taskId);

    /**
     * @brief 获取任务的 payload JSON
     *
     * 返回任务的完整配置数据，用于分发到 Worker。
     *
     * @param taskId 任务 ID
     * @return payload JSON 字符串，任务不存在时返回空字符串
     */
    std::string GetTaskPayload(const std::string& taskId) const;

    /**
     * @brief 完成任务并推进状态机
     *
     * 由 MasterService 在收到 Worker 响应后调用，
     * 更新任务状态并重新计算作业状态。
     *
     * @param taskId 任务 ID
     * @param success 是否成功
     * @param resultRef 结果文件引用路径
     * @param message 结果消息或错误信息
     */
    void CompleteTask(const std::string& taskId,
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
    // ==================== 内部类型 ====================

    /**
     * @struct TaskRecord
     * @brief 任务记录
     *
     * 存储任务的完整运行时信息，包括状态、结果等。
     */
    struct TaskRecord {
        std::string taskId;       ///< 任务唯一标识
        std::string jobId;        ///< 所属作业 ID
        std::string algorithm;    ///< 算法名称（如 "bellhop-tl"）
        std::string payloadRef;   ///< Payload 引用路径（如 "inline://taskId"）
        std::string payloadJson;  ///< Payload JSON 内容
        std::string shardKey;     ///< 分片参数标识（如 "freq100_depth10"）
        TaskStatus status = TaskStatus::kPending;  ///< 任务状态
        int errorCode = 0;        ///< 错误码，0 表示无错误
        std::string resultRef;    ///< 结果文件引用路径（Master 本地）
        std::string message;      ///< 结果消息或错误信息
    };

    /**
     * @struct JobRecord
     * @brief 作业记录
     *
     * 存储作业的运行时信息，包括任务列表和聚合状态。
     */
    struct JobRecord {
        std::string jobId;       ///< 作业唯一标识（UUID）
        std::string algorithm;   ///< 算法名称
        JobStatus status = JobStatus::kPending;  ///< 作业状态
        int taskTotal = 0;       ///< 任务总数
        int taskSuccess = 0;     ///< 成功任务数
        int taskFailed = 0;      ///< 失败任务数
        int taskCanceled = 0;    ///< 已取消任务数
        std::string resultRef;                    ///< 最终结果路径: outputs/{jobId}/result.json
        std::vector<std::string> resultRefs;      ///< 所有成功分片的结果文件路径
        std::vector<std::string> taskIds;         ///< 关联的任务 ID 列表
    };

    // ==================== 内部方法 ====================

    // Job/Task 内部方法
    void RecalculateJobLocked(const std::string& jobId);  ///< 重新计算作业状态
    void AggregateResults(JobRecord& job);                 ///< 聚合多分片结果到 result.json
    void SetTaskRunningLocked(const std::string& taskId);  ///< 加锁版本的任务状态更新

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

    // Job/Task 存储
    mutable bthread_rwlock_t m_jobRwMutex;  ///< Job/Task 读写锁
    std::unordered_map<std::string, JobRecord> m_jobMap;   ///< Job ID -> JobRecord
    std::unordered_map<std::string, TaskRecord> m_taskMap; ///< Task ID -> TaskRecord

    // Worker 列表文件
    std::string m_workerListPath;   ///< Worker 列表文件路径
    mutable bthread_mutex_t m_workerFileMutex;  ///< Worker 文件操作互斥锁

    // Worker 算法能力：endpoint -> supported algorithms
    std::unordered_map<std::string, std::vector<std::string>> m_workerAlgorithms;

    AlgorithmRegistry* m_algorithmRegistry = nullptr;  ///< 算法元数据注册表（用于 merge 策略），非拥有
};

}  // namespace dcp

#endif  // DCP_MASTER_RUNTIME_JOB_RUNTIME_H
