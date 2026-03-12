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
 * - Worker 管理：注册、心跳、在线状态检测
 * - workers.list 文件：供 brpc file:// 命名服务使用
 *
 * @section job_runtime_thread_safety 线程安全
 *
 * 使用 bthread_rwlock_t 实现读写锁，支持多读单写：
 * - 读操作（QueryJob、GetTaskPayload）：使用读锁
 * - 写操作（CreateJob、CompleteTask、CancelJob）：使用写锁
 *
 * @section job_runtime_time_unit 时间单位
 *
 * 所有时间相关参数统一使用秒作为单位，便于理解和配置。
 *
 * @see dcp::MasterService
 */

#ifndef DCP_MASTER_RUNTIME_JOB_RUNTIME_H
#define DCP_MASTER_RUNTIME_JOB_RUNTIME_H

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

#include "bthread/bthread.h"
#include "bthread/unstable.h"
#include "model/JobModel.h"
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
 * 2. Init()：初始化 Worker 列表文件，启动后台扫描
 * 3. 运行：处理 Job/Task/Worker 操作请求
 * 4. 析构：停止后台扫描，销毁锁
 */
class JobRuntime {
public:
    /**
     * @brief 构造函数
     * @param nowSecProvider 当前时间秒回调（用于测试注入），为空时使用默认实现
     */
    explicit JobRuntime(const std::function<uint64_t()>& nowSecProvider = {});

    /**
     * @brief 析构函数
     *
     * 停止后台扫描线程，销毁所有同步原语。
     */
    ~JobRuntime();

    /**
     * @brief 初始化
     *
     * 创建 Worker 列表文件，启动后台扫描定时器。
     *
     * @param workerListPath Worker 列表文件路径
     * @return true 初始化成功，false 初始化失败
     */
    bool Init(const std::string& workerListPath);

    // ==================== Job/Task 操作 ====================
    /// @name Job/Task 操作
    /// @{

    /**
     * @brief 创建作业及关联任务
     *
     * 生成唯一的 jobId 和 taskId，创建 JobRecord 和 TaskRecord，
     * 将任务状态初始化为 PENDING。
     *
     * @param requestId 请求追踪 ID
     * @param shardPayloads 分片后的 payload 列表，每个元素对应一个任务
     * @param[out] response 响应对象，包含 jobId 和状态
     */
    void CreateJob(const std::string& requestId,
                   const std::vector<std::string>& shardPayloads,
                   dcp::v1::SubmitJobResponse* response);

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
     * 将 Worker 添加到在线列表，写入 workers.list 文件。
     * 如果 Worker 已存在，则更新心跳时间。
     *
     * @param request 注册请求，包含 endpoint
     * @param[out] response 响应对象
     */
    void RegisterWorker(const dcp::v1::RegisterWorkerRequest& request,
                        dcp::v1::RegisterWorkerResponse* response);

    /**
     * @brief 处理 Worker 心跳
     *
     * 更新 Worker 的最后心跳时间，保持在线状态。
     *
     * @param request 心跳请求
     * @param[out] response 响应对象
     */
    void Heartbeat(const dcp::v1::HeartbeatRequest& request,
                   dcp::v1::HeartbeatResponse* response);

    /**
     * @brief 注销 Worker
     *
     * 从在线列表移除 Worker，从 workers.list 文件删除。
     *
     * @param request 注销请求
     * @param[out] response 响应对象
     */
    void UnregisterWorker(const dcp::v1::UnregisterWorkerRequest& request,
                          dcp::v1::UnregisterWorkerResponse* response);

    /**
     * @brief 查询 Worker 快照
     *
     * 返回指定 Worker 的状态信息。
     *
     * @param endpoint Worker 地址
     * @param[out] out Worker 快照
     * @return true 找到 Worker，false Worker 不存在
     */
    bool QueryWorker(const std::string& endpoint, WorkerSnapshot* out);

    /**
     * @brief 获取在线 Worker 快照列表
     *
     * 返回所有在线 Worker 的状态信息。
     *
     * @return Worker 快照列表
     */
    std::vector<WorkerSnapshot> GetOnlineWorkerSnapshots();

    /// @}

    // ==================== 配置 ====================
    /// @name 配置
    /// @{

    /**
     * @brief 获取心跳超时（秒）
     *
     * 超过此时间未收到心跳的 Worker 将被判定为离线。
     *
     * @return 心跳超时秒数
     */
    uint32_t GetHeartbeatTimeoutSec() const { return m_heartbeatTimeoutSec; }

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
        TaskStatus status = TaskStatus::kPending;  ///< 任务状态
        int errorCode = 0;        ///< 错误码，0 表示无错误
        std::string resultRef;    ///< 结果文件引用路径
        std::string message;      ///< 结果消息或错误信息
    };

    /**
     * @struct JobRecord
     * @brief 作业记录
     *
     * 存储作业的运行时信息，包括任务列表和聚合状态。
     */
    struct JobRecord {
        std::string jobId;       ///< 作业唯一标识
        std::string requestId;   ///< 请求追踪 ID
        JobStatus status = JobStatus::kPending;  ///< 作业状态
        int taskTotal = 0;       ///< 任务总数
        int taskSuccess = 0;     ///< 成功任务数
        int taskFailed = 0;      ///< 失败任务数
        int taskCanceled = 0;    ///< 已取消任务数
        std::string resultRef;   ///< 结果文件引用路径（第一个成功任务的结果）
        std::vector<std::string> taskIds;  ///< 关联的任务 ID 列表
    };

    /**
     * @struct WorkerRecord
     * @brief Worker 记录
     *
     * 存储 Worker 的运行时信息，用于心跳超时检测。
     */
    struct WorkerRecord {
        std::string endpoint;    ///< Worker 地址（ip:port）
        bool online = false;     ///< 是否在线
        uint64_t lastHeartbeatSec = 0;  ///< 最后心跳时间戳（秒）
    };

    // ==================== 内部方法 ====================

    /**
     * @brief 默认时间回调
     * @return 当前时间戳（秒）
     */
    static uint64_t DefaultNowSec();

    /**
     * @brief 启动后台扫描定时器
     */
    void StartBackgroundScan();

    /**
     * @brief 停止后台扫描定时器
     */
    void StopBackgroundScan();

    /**
     * @brief 扫描定时器回调包装函数
     * @param arg JobRuntime 实例指针
     */
    static void OnScanTimerWrapper(void* arg);

    /**
     * @brief 调度下一次扫描
     */
    void ScheduleNextScan();

    /**
     * @brief 执行后台扫描
     *
     * 清理超时的离线 Worker。
     */
    void DoBackgroundScan();

    // Job/Task 内部方法
    std::string GenerateJobIdLocked();   ///< 生成唯一的作业 ID
    std::string GenerateTaskIdLocked();  ///< 唯一的任务 ID
    void RecalculateJobLocked(const std::string& jobId);  ///< 重新计算作业状态
    void SetTaskRunningLocked(const std::string& taskId); ///< 加锁版本的任务状态更新

    // Worker 内部方法
    void AddWorkerToFile(const std::string& endpoint);    ///< 添加 Worker 到文件
    void RemoveWorkerFromFile(const std::string& endpoint); ///< 从文件移除 Worker
    std::vector<std::string> ReadWorkerEndpoints();       ///< 读取 Worker 列表
    void RewriteWorkerFile(const std::vector<std::string>& endpoints);  ///< 重写 Worker 文件
    std::vector<std::string> GetOfflineWorkerEndpointsLocked();  ///< 获取离线 Worker 列表
    bool IsWorkerOnlineLocked(const std::string& endpoint);      ///< 检查 Worker 是否在线
    WorkerSnapshot ToWorkerSnapshotLocked(const WorkerRecord& worker) const;  ///< 转换为快照

    /**
     * @brief 确保文件所在目录存在
     * @param filePath 文件路径
     * @return true 成功，false 失败
     */
    static bool EnsureDirectoryExists(const std::string& filePath);

    // ==================== 成员变量 ====================

    // 时间回调
    std::function<uint64_t()> m_nowSecProvider;  ///< 当前时间回调，支持测试注入

    // 配置（时间单位：秒）
    uint32_t m_heartbeatTimeoutSec = 15;  ///< 心跳超时阈值

    // Job/Task 存储
    mutable bthread_rwlock_t m_jobRwMutex;  ///< Job/Task 读写锁
    std::unordered_map<std::string, JobRecord> m_jobMap;   ///< Job ID -> JobRecord
    std::unordered_map<std::string, TaskRecord> m_taskMap; ///< Task ID -> TaskRecord

    // Worker 存储
    mutable bthread_rwlock_t m_workerRwMutex;  ///< Worker 读写锁
    std::unordered_map<std::string, WorkerRecord> m_workerMap;  ///< endpoint -> WorkerRecord

    // Worker 列表文件
    std::string m_workerListPath;   ///< Worker 列表文件路径
    bthread_mutex_t m_workerFileMutex;  ///< Worker 文件操作互斥锁

    // 后台扫描
    std::atomic<bool> m_running{false};  ///< 后台扫描运行标志
    bthread_timer_t m_scanTimerId{0};    ///< 扫描定时器 ID
};

}  // namespace dcp

#endif  // DCP_MASTER_RUNTIME_JOB_RUNTIME_H
