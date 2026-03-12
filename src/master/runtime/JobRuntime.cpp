/**
 * @file JobRuntime.cpp
 * @brief 作业运行时管理实现
 *
 * 统一管理 Job/Task/Worker 的运行时状态。
 *
 * @section job_runtime_impl_design 实现设计
 *
 * - 存储模型：内存存储，使用 unordered_map 快速查找
 * - 并发控制：bthread_rwlock_t 读写锁，支持高并发读
 * - 后台任务：bthread_timer 定时扫描离线 Worker
 * - 文件同步：workers.list 文件供 brpc 命名服务使用
 *
 * @section job_runtime_impl_time 时间单位
 *
 * 所有时间相关参数统一使用秒作为单位。
 */

#include "runtime/JobRuntime.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>

#include <butil/logging.h>
#include <butil/time.h>

#include "bthread/rwlock.h"

#include "error/ErrorCode.h"
#include "id/IdGenerator.h"

namespace dcp {

namespace {
/// Job ID 长度
constexpr std::size_t kJobIdLength = 16;
/// 后台扫描间隔（秒）
constexpr uint32_t kScanIntervalSec = 1;
}

// ==================== 构造/析构 ====================

/**
 * @brief 构造函数
 *
 * 初始化时间回调和同步原语。
 *
 * @param nowSecProvider 时间回调函数，为空时使用默认实现
 */
JobRuntime::JobRuntime(const std::function<uint64_t()>& nowSecProvider) {
    // 设置时间回调：优先使用传入的回调，否则使用默认实现
    m_nowSecProvider = nowSecProvider
        ? nowSecProvider
        : std::function<uint64_t()>([]() { return JobRuntime::DefaultNowSec(); });
    // 初始化读写锁
    bthread_rwlock_init(&m_jobRwMutex, nullptr);
    bthread_rwlock_init(&m_workerRwMutex, nullptr);
    // 初始化互斥锁（用于文件操作）
    bthread_mutex_init(&m_workerFileMutex, nullptr);
}

/**
 * @brief 析构函数
 *
 * 停止后台扫描，销毁同步原语。
 */
JobRuntime::~JobRuntime() {
    StopBackgroundScan();
    bthread_rwlock_destroy(&m_jobRwMutex);
    bthread_rwlock_destroy(&m_workerRwMutex);
    bthread_mutex_destroy(&m_workerFileMutex);
}

/**
 * @brief 初始化
 *
 * 创建 Worker 列表文件和目录，启动后台扫描定时器。
 *
 * @param workerListPath Worker 列表文件路径
 * @return true 成功，false 失败
 */
bool JobRuntime::Init(const std::string& workerListPath) {
    m_workerListPath = workerListPath;

    // 步骤 1：确保目录存在
    if (!EnsureDirectoryExists(workerListPath)) {
        LOG(ERROR) << "Failed to create directory for worker list: " << workerListPath;
        return false;
    }

    // 步骤 2：创建空文件（如果不存在）
    {
        std::ofstream file(workerListPath, std::ios::app);
        if (!file.is_open()) {
            LOG(ERROR) << "Failed to create worker list file: " << workerListPath;
            return false;
        }
    }

    // 步骤 3：启动后台扫描
    StartBackgroundScan();
    LOG(INFO) << "JobRuntime initialized: worker_list=" << workerListPath;
    return true;
}

// ==================== 时间回调 ====================

/**
 * @brief 默认时间回调
 *
 * 使用 steady_clock 获取单调递增的时间戳。
 *
 * @return 当前时间戳（秒）
 */
uint64_t JobRuntime::DefaultNowSec() {
    const auto now = std::chrono::steady_clock::now();
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::seconds>(now.time_since_epoch()).count());
}

// ==================== 后台扫描 ====================

/**
 * @brief 启动后台扫描
 *
 * 使用原子标志确保只启动一次。
 */
void JobRuntime::StartBackgroundScan() {
    // exchange 返回旧值，如果旧值为 true 表示已经启动
    if (m_running.exchange(true)) {
        return;
    }
    ScheduleNextScan();
}

/**
 * @brief 停止后台扫描
 *
 * 设置停止标志并取消定时器。
 */
void JobRuntime::StopBackgroundScan() {
    if (!m_running.exchange(false)) {
        return;  // 已经停止
    }
    if (m_scanTimerId != 0) {
        bthread_timer_del(m_scanTimerId);
        m_scanTimerId = 0;
    }
}

/**
 * @brief 扫描定时器回调包装函数
 *
 * 静态函数，用于 bthread_timer_add 回调。
 *
 * @param arg JobRuntime 实例指针
 */
void JobRuntime::OnScanTimerWrapper(void* arg) {
    auto* self = static_cast<JobRuntime*>(arg);
    if (!self->m_running.load()) return;

    // 执行扫描
    self->DoBackgroundScan();

    // 调度下一次扫描
    if (self->m_running.load()) {
        self->ScheduleNextScan();
    }
}

/**
 * @brief 调度下一次扫描
 *
 * 使用 bthread_timer_add 设置定时器。
 */
void JobRuntime::ScheduleNextScan() {
    timespec ts = butil::seconds_from_now(kScanIntervalSec);
    int rc = bthread_timer_add(&m_scanTimerId, ts, &JobRuntime::OnScanTimerWrapper, this);
    if (rc != 0) {
        LOG(ERROR) << "Failed to schedule background scan timer: " << rc;
    }
}

/**
 * @brief 执行后台扫描
 *
 * 清理超时的离线 Worker。
 */
void JobRuntime::DoBackgroundScan() {
    // 获取离线 Worker 列表
    auto offlineEndpoints = GetOfflineWorkerEndpointsLocked();
    for (const auto& endpoint : offlineEndpoints) {
        LOG(WARNING) << "Removing offline worker: " << endpoint;
        // 从文件中移除
        RemoveWorkerFromFile(endpoint);
        // 从内存中移除
        bthread::RWLockWrGuard lock(m_workerRwMutex);
        m_workerMap.erase(endpoint);
    }
}

// ==================== Job/Task 操作 ====================

/**
 * @brief 创建作业及关联任务
 *
 * 流程：
 * 1. 生成唯一的 jobId
 * 2. 为每个分片生成 taskId 和 TaskRecord
 * 3. 创建 JobRecord 并关联任务
 * 4. 填充响应
 *
 * @param requestId 请求追踪 ID
 * @param shardPayloads 分片后的 payload 列表
 * @param[out] response 响应对象
 */
void JobRuntime::CreateJob(
    const std::string& requestId,
    const std::vector<std::string>& shardPayloads,
    dcp::v1::SubmitJobResponse* response) {

    bthread::RWLockWrGuard lock(m_jobRwMutex);

    // 步骤 1：生成唯一的作业 ID
    const std::string jobId = GenerateJobIdLocked();

    // 步骤 2：创建作业记录
    JobRecord job;
    job.jobId = jobId;
    job.requestId = requestId;
    job.status = JobStatus::kPending;
    job.taskSuccess = 0;
    job.taskFailed = 0;
    job.taskCanceled = 0;
    job.resultRef = "";
    job.taskTotal = static_cast<int>(shardPayloads.size());

    // 步骤 3：为每个分片创建任务记录
    for (size_t i = 0; i < shardPayloads.size(); ++i) {
        const std::string taskId = GenerateTaskIdLocked();
        job.taskIds.push_back(taskId);

        TaskRecord task;
        task.taskId = taskId;
        task.jobId = jobId;
        task.algorithm = "bellhop-tl";  // 算法名称
        task.payloadRef = "inline://" + taskId;  // 内联 payload 引用
        task.payloadJson = shardPayloads[i];
        task.status = TaskStatus::kPending;
        task.errorCode = 0;
        task.resultRef = "";
        task.message = "";

        m_taskMap[taskId] = task;
    }

    // 步骤 4：保存作业记录
    m_jobMap[jobId] = job;

    // 步骤 5：填充响应
    response->set_code(0);
    response->set_job_id(jobId);
    response->set_status("ACCEPTED");
}

/**
 * @brief 查询作业状态
 *
 * 返回作业的详细状态信息，包括任务列表和进度百分比。
 *
 * @param jobId 作业 ID
 * @param[out] response 响应对象
 */
void JobRuntime::QueryJob(
    const std::string& jobId,
    dcp::v1::QueryJobResponse* response) {

    bthread::RWLockRdGuard lock(m_jobRwMutex);

    // 查找作业
    auto iter = m_jobMap.find(jobId);
    if (iter == m_jobMap.end()) {
        response->set_code(static_cast<int>(ErrorCode::kNotFound));
        response->set_message("job_id not found");
        return;
    }

    const JobRecord& job = iter->second;

    // 填充作业基本信息
    response->set_code(0);
    response->set_found(true);
    response->set_job_id(job.jobId);
    response->set_status(JobStatusToString(job.status));
    response->set_task_total(job.taskTotal);
    response->set_task_success(job.taskSuccess);
    response->set_task_failed(job.taskFailed);
    response->set_result_ref(job.resultRef);

    // 计算进度百分比
    if (job.taskTotal > 0) {
        response->set_progress(
            static_cast<double>(job.taskSuccess + job.taskFailed + job.taskCanceled)
            * 100.0 / static_cast<double>(job.taskTotal));
    } else {
        response->set_progress(0.0);
    }

    // 填充任务列表
    for (const auto& taskId : job.taskIds) {
        auto taskIter = m_taskMap.find(taskId);
        if (taskIter == m_taskMap.end()) continue;

        const TaskRecord& task = taskIter->second;
        auto* info = response->add_tasks();
        info->set_task_id(task.taskId);
        info->set_status(TaskStatusToString(task.status));
        info->set_result_ref(task.resultRef);
        info->set_message(task.message);
    }
}

/**
 * @brief 取消作业
 *
 * 状态流转：
 * - PENDING 任务 -> CANCELED
 * - RUNNING 任务 -> CANCELING（等待 Worker 确认）
 * - 如果没有 RUNNING 任务，作业直接进入 CANCELED 状态
 *
 * @param jobId 作业 ID
 * @param[out] response 响应对象
 */
void JobRuntime::CancelJob(
    const std::string& jobId,
    dcp::v1::CancelJobResponse* response) {

    bthread::RWLockWrGuard lock(m_jobRwMutex);

    // 查找作业
    auto jobIter = m_jobMap.find(jobId);
    if (jobIter == m_jobMap.end()) {
        response->set_code(static_cast<int>(ErrorCode::kNotFound));
        response->set_message("job not found");
        return;
    }

    JobRecord& job = jobIter->second;

    // 检查作业是否已处于终态
    if (job.status == JobStatus::kSuccess ||
        job.status == JobStatus::kFailed ||
        job.status == JobStatus::kCanceled) {
        response->set_code(static_cast<int>(ErrorCode::kConflict));
        response->set_message("job is already in terminal state");
        response->set_accepted(false);
        return;
    }

    // 设置作业状态为取消中
    job.status = JobStatus::kCanceling;
    int canceledCount = 0;
    int runningCount = 0;

    // 遍历任务，更新状态
    for (const auto& tid : job.taskIds) {
        auto taskIter = m_taskMap.find(tid);
        if (taskIter == m_taskMap.end()) continue;
        TaskRecord& task = taskIter->second;
        switch (task.status) {
            case TaskStatus::kPending:
                // PENDING 任务直接取消
                task.status = TaskStatus::kCanceled;
                canceledCount++;
                break;
            case TaskStatus::kRunning:
                // RUNNING 任务需要等待 Worker 确认
                task.status = TaskStatus::kCanceling;
                runningCount++;
                break;
            default:
                break;
        }
    }

    // 如果没有 RUNNING 任务，作业直接取消
    if (runningCount == 0) {
        job.status = JobStatus::kCanceled;
    }

    // 重新计算作业状态
    RecalculateJobLocked(jobId);

    // 填充响应
    response->set_code(0);
    response->set_accepted(true);
    response->set_canceled_task_count(canceledCount);
    response->set_running_task_count(runningCount);
}

/**
 * @brief 将任务设为 RUNNING 状态
 *
 * 同时将作业状态设为 RUNNING（如果当前是 PENDING）。
 *
 * @param taskId 任务 ID
 */
void JobRuntime::SetTaskRunning(const std::string& taskId) {
    bthread::RWLockWrGuard lock(m_jobRwMutex);
    SetTaskRunningLocked(taskId);
}

/**
 * @brief SetTaskRunning 的加锁版本
 *
 * @param taskId 任务 ID
 */
void JobRuntime::SetTaskRunningLocked(const std::string& taskId) {
    auto taskIter = m_taskMap.find(taskId);
    if (taskIter == m_taskMap.end()) {
        LOG(WARNING) << "SetTaskRunning: task not found: " << taskId;
        return;
    }

    TaskRecord& task = taskIter->second;
    if (task.status != TaskStatus::kPending) {
        LOG(WARNING) << "SetTaskRunning: task is not PENDING: " << taskId;
        return;
    }

    // 更新任务状态
    task.status = TaskStatus::kRunning;

    // 如果作业是 PENDING，更新为 RUNNING
    auto jobIter = m_jobMap.find(task.jobId);
    if (jobIter != m_jobMap.end() && jobIter->second.status == JobStatus::kPending) {
        jobIter->second.status = JobStatus::kRunning;
    }

    LOG(INFO) << "Task set to RUNNING: " << taskId;
}

/**
 * @brief 获取任务的 payload JSON
 *
 * @param taskId 任务 ID
 * @return payload JSON 字符串，任务不存在时返回空字符串
 */
std::string JobRuntime::GetTaskPayload(const std::string& taskId) const {
    bthread::RWLockRdGuard lock(m_jobRwMutex);
    auto iter = m_taskMap.find(taskId);
    if (iter == m_taskMap.end()) {
        return "";
    }
    return iter->second.payloadJson;
}

/**
 * @brief 完成任务并推进状态机
 *
 * 更新任务状态，并重新计算作业状态。
 *
 * @param taskId 任务 ID
 * @param success 是否成功
 * @param resultRef 结果文件引用路径
 * @param message 结果消息或错误信息
 */
void JobRuntime::CompleteTask(const std::string& taskId,
                              bool success,
                              const std::string& resultRef,
                              const std::string& message) {
    bthread::RWLockWrGuard lock(m_jobRwMutex);

    auto taskIter = m_taskMap.find(taskId);
    if (taskIter == m_taskMap.end()) {
        LOG(WARNING) << "CompleteTask: task not found: " << taskId;
        return;
    }

    TaskRecord& task = taskIter->second;
    // 检查任务是否已处于终态
    if (task.status == TaskStatus::kSuccess || task.status == TaskStatus::kFailed ||
        task.status == TaskStatus::kCanceled) {
        return;  // 幂等操作，忽略重复完成
    }

    // 更新任务状态
    if (success) {
        task.status = TaskStatus::kSuccess;
        task.resultRef = resultRef;
        task.message = message;
    } else {
        task.status = TaskStatus::kFailed;
        task.errorCode = static_cast<int>(ErrorCode::kInternal);
        task.message = message;
    }

    // 重新计算作业状态
    RecalculateJobLocked(task.jobId);
}

// ==================== Worker 操作 ====================

/**
 * @brief 注册 Worker
 *
 * 如果 Worker 已存在，更新心跳时间；否则创建新记录。
 *
 * @param request 注册请求
 * @param[out] response 响应对象
 */
void JobRuntime::RegisterWorker(
    const dcp::v1::RegisterWorkerRequest& request,
    dcp::v1::RegisterWorkerResponse* response) {

    const std::string& endpoint = request.endpoint();

    {
        bthread::RWLockWrGuard lock(m_workerRwMutex);

        // 检查 Worker 是否已存在
        auto iter = m_workerMap.find(endpoint);
        if (iter != m_workerMap.end()) {
            // Worker 已存在，更新心跳时间
            iter->second.online = true;
            iter->second.lastHeartbeatSec = m_nowSecProvider();
            response->set_code(0);
            response->set_message("ok");
            response->set_detected_endpoint(endpoint);
            LOG(INFO) << "Worker re-registered: endpoint=" << endpoint;
            return;
        }

        // 创建新 Worker 记录
        WorkerRecord worker;
        worker.endpoint = endpoint;
        worker.online = true;
        worker.lastHeartbeatSec = m_nowSecProvider();
        m_workerMap[endpoint] = worker;
    }

    // 添加到 Worker 列表文件
    AddWorkerToFile(endpoint);

    response->set_code(0);
    response->set_message("ok");
    response->set_detected_endpoint(endpoint);
    LOG(INFO) << "Worker registered: endpoint=" << endpoint;
}

/**
 * @brief 处理 Worker 心跳
 *
 * 更新 Worker 的最后心跳时间。
 *
 * @param request 心跳请求
 * @param[out] response 响应对象
 */
void JobRuntime::Heartbeat(
    const dcp::v1::HeartbeatRequest& request,
    dcp::v1::HeartbeatResponse* response) {

    bthread::RWLockWrGuard lock(m_workerRwMutex);

    auto iter = m_workerMap.find(request.endpoint());
    if (iter == m_workerMap.end()) {
        response->set_code(static_cast<int>(ErrorCode::kNotFound));
        response->set_message("worker not found");
        return;
    }

    // 更新心跳时间和在线状态
    iter->second.lastHeartbeatSec = m_nowSecProvider();
    iter->second.online = true;
    response->set_code(0);
    response->set_message("ok");
}

/**
 * @brief 注销 Worker
 *
 * 从内存和文件中移除 Worker。
 *
 * @param request 注销请求
 * @param[out] response 响应对象
 */
void JobRuntime::UnregisterWorker(
    const dcp::v1::UnregisterWorkerRequest& request,
    dcp::v1::UnregisterWorkerResponse* response) {

    {
        bthread::RWLockWrGuard lock(m_workerRwMutex);

        auto iter = m_workerMap.find(request.endpoint());
        if (iter == m_workerMap.end()) {
            response->set_code(static_cast<int>(ErrorCode::kNotFound));
            response->set_message("worker not found");
            return;
        }
        m_workerMap.erase(iter);
    }

    // 从文件中移除
    RemoveWorkerFromFile(request.endpoint());

    response->set_code(0);
    response->set_message("ok");
    LOG(INFO) << "Worker unregistered: endpoint=" << request.endpoint();
}

/**
 * @brief 查询 Worker 快照
 *
 * @param endpoint Worker 地址
 * @param[out] out Worker 快照
 * @return true 找到 Worker，false Worker 不存在
 */
bool JobRuntime::QueryWorker(const std::string& endpoint, WorkerSnapshot* out) {
    bthread::RWLockRdGuard lock(m_workerRwMutex);

    auto iter = m_workerMap.find(endpoint);
    if (iter == m_workerMap.end()) return false;

    const WorkerRecord& w = iter->second;
    uint64_t nowSec = m_nowSecProvider();
    out->endpoint = w.endpoint;
    // 检查心跳是否超时
    out->online = w.online && (nowSec - w.lastHeartbeatSec < m_heartbeatTimeoutSec);
    out->lastHeartbeatMs = w.lastHeartbeatSec * 1000;
    return true;
}

/**
 * @brief 获取在线 Worker 快照列表
 *
 * @return 在线 Worker 的快照列表
 */
std::vector<WorkerSnapshot> JobRuntime::GetOnlineWorkerSnapshots() {
    bthread::RWLockRdGuard lock(m_workerRwMutex);
    std::vector<WorkerSnapshot> snapshots;
    uint64_t nowSec = m_nowSecProvider();
    for (const auto& [ep, w] : m_workerMap) {
        // 检查心跳是否超时
        bool isOnline = w.online && (nowSec - w.lastHeartbeatSec < m_heartbeatTimeoutSec);
        if (isOnline) {
            snapshots.push_back(ToWorkerSnapshotLocked(w));
        }
    }
    return snapshots;
}

// ==================== 内部方法 ====================

/**
 * @brief 生成唯一的作业 ID
 *
 * 循环生成直到找到未使用的 ID。
 *
 * @return 唯一的作业 ID
 */
std::string JobRuntime::GenerateJobIdLocked() {
    for (;;) {
        const std::string jobId = GenerateRandomAlphaNumericId(kJobIdLength);
        if (m_jobMap.find(jobId) == m_jobMap.end()) return jobId;
    }
}

/**
 * @brief 生成唯一的任务 ID
 *
 * 循环生成直到找到未使用的 ID。
 *
 * @return 唯一的任务 ID
 */
std::string JobRuntime::GenerateTaskIdLocked() {
    for (;;) {
        const std::string taskId = GenerateRandomAlphaNumericId(kJobIdLength);
        if (m_taskMap.find(taskId) == m_taskMap.end()) return taskId;
    }
}

/**
 * @brief 重新计算作业状态
 *
 * 聚合所有任务状态，计算作业的最终状态。
 *
 * 状态计算规则：
 * - 所有任务都完成（SUCCESS/FAILED/CANCELED）-> 作业进入终态
 * - 有 CANCELING 任务或作业状态为 CANCELING -> 作业保持 CANCELING
 * - 有 RUNNING 任务 -> 作业 RUNNING
 * - 否则 -> 作业 PENDING
 *
 * @param jobId 作业 ID
 */
void JobRuntime::RecalculateJobLocked(const std::string& jobId) {
    auto jobIter = m_jobMap.find(jobId);
    if (jobIter == m_jobMap.end()) return;

    JobRecord& job = jobIter->second;
    int successCount = 0, failedCount = 0, canceledCount = 0;
    int runningCount = 0, cancelingCount = 0;
    std::string firstResultRef;

    // 统计各状态任务数量
    for (const auto& tid : job.taskIds) {
        auto taskIter = m_taskMap.find(tid);
        if (taskIter == m_taskMap.end()) continue;
        const TaskRecord& task = taskIter->second;
        switch (task.status) {
            case TaskStatus::kSuccess:
                ++successCount;
                // 记录第一个成功任务的结果引用
                if (firstResultRef.empty()) firstResultRef = task.resultRef;
                break;
            case TaskStatus::kFailed:   ++failedCount; break;
            case TaskStatus::kCanceled: ++canceledCount; break;
            case TaskStatus::kRunning:  ++runningCount; break;
            case TaskStatus::kCanceling: ++cancelingCount; break;
            default: break;
        }
    }

    // 更新作业统计
    job.taskTotal = static_cast<int>(job.taskIds.size());
    job.taskSuccess = successCount;
    job.taskFailed = failedCount;
    job.taskCanceled = canceledCount;
    job.resultRef = firstResultRef;

    // 计算作业最终状态
    int terminalCount = successCount + failedCount + canceledCount;
    if (job.taskTotal > 0 && terminalCount == job.taskTotal) {
        // 所有任务都已完成，确定终态
        if (canceledCount > 0)     job.status = JobStatus::kCanceled;
        else if (failedCount > 0)  job.status = JobStatus::kFailed;
        else                       job.status = JobStatus::kSuccess;
        return;
    }

    // 有取消中的任务，保持取消中状态
    if (cancelingCount > 0 || job.status == JobStatus::kCanceling) {
        job.status = JobStatus::kCanceling;
        return;
    }

    // 根据运行中任务数量确定状态
    job.status = (runningCount > 0) ? JobStatus::kRunning : JobStatus::kPending;
}

// ==================== Worker 文件管理 ====================

/**
 * @brief 添加 Worker 到文件
 *
 * 追加 Worker endpoint 到 workers.list 文件。
 *
 * @param endpoint Worker 地址
 */
void JobRuntime::AddWorkerToFile(const std::string& endpoint) {
    std::lock_guard<bthread_mutex_t> lock(m_workerFileMutex);

    if (m_workerListPath.empty()) {
        LOG(ERROR) << "Worker list file not initialized";
        return;
    }

    // 读取现有列表
    auto endpoints = ReadWorkerEndpoints();

    // 检查是否已存在
    if (std::find(endpoints.begin(), endpoints.end(), endpoint) != endpoints.end()) {
        LOG(INFO) << "Worker already in list: " << endpoint;
        return;
    }

    // 追加到文件
    std::ofstream file(m_workerListPath, std::ios::app);
    if (file.is_open()) {
        file << endpoint << "\n";
        file.close();
        LOG(INFO) << "Worker added to list: " << endpoint;
    } else {
        LOG(ERROR) << "Failed to append worker to file: " << m_workerListPath;
    }
}

/**
 * @brief 从文件移除 Worker
 *
 * 重写 workers.list 文件，排除指定的 endpoint。
 *
 * @param endpoint Worker 地址
 */
void JobRuntime::RemoveWorkerFromFile(const std::string& endpoint) {
    std::lock_guard<bthread_mutex_t> lock(m_workerFileMutex);

    if (m_workerListPath.empty()) {
        LOG(ERROR) << "Worker list file not initialized";
        return;
    }

    // 读取现有列表
    auto endpoints = ReadWorkerEndpoints();

    // 移除指定 endpoint
    auto it = std::remove(endpoints.begin(), endpoints.end(), endpoint);
    if (it == endpoints.end()) {
        LOG(WARNING) << "Worker not found for removal: " << endpoint;
        return;
    }

    endpoints.erase(it, endpoints.end());
    RewriteWorkerFile(endpoints);
    LOG(INFO) << "Worker removed from list: " << endpoint;
}

/**
 * @brief 读取 Worker endpoint 列表
 *
 * 从 workers.list 文件读取所有 endpoint。
 *
 * @return endpoint 列表
 */
std::vector<std::string> JobRuntime::ReadWorkerEndpoints() {
    std::vector<std::string> endpoints;
    std::ifstream file(m_workerListPath);
    if (!file.is_open()) {
        return endpoints;
    }

    std::string line;
    while (std::getline(file, line)) {
        // 跳过空行和注释行
        if (line.empty() || line[0] == '#') {
            continue;
        }
        endpoints.push_back(line);
    }
    file.close();

    return endpoints;
}

/**
 * @brief 重写 Worker 文件
 *
 * 使用临时文件原子更新 workers.list。
 *
 * @param endpoints 新的 endpoint 列表
 */
void JobRuntime::RewriteWorkerFile(const std::vector<std::string>& endpoints) {
    // 写入临时文件
    std::string tempPath = m_workerListPath + ".tmp";
    std::ofstream file(tempPath, std::ios::trunc);
    if (!file.is_open()) {
        LOG(ERROR) << "Failed to open worker list temp file: " << tempPath;
        return;
    }

    // 写入文件头注释
    file << "# Worker list for brpc file:// naming service\n";
    file << "# Auto-generated by dcp JobRuntime\n";
    file << "# Format: ip:port (one per line)\n\n";

    // 写入 endpoint 列表
    for (const auto& endpoint : endpoints) {
        file << endpoint << "\n";
    }

    file.close();

    // 原子重命名
    if (std::rename(tempPath.c_str(), m_workerListPath.c_str()) != 0) {
        LOG(ERROR) << "Failed to rename worker list file: " << tempPath << " -> " << m_workerListPath;
    }
}

/**
 * @brief 获取离线 Worker endpoint 列表
 *
 * 检查心跳超时的 Worker。
 *
 * @return 离线 Worker 的 endpoint 列表
 */
std::vector<std::string> JobRuntime::GetOfflineWorkerEndpointsLocked() {
    bthread::RWLockRdGuard lock(m_workerRwMutex);
    std::vector<std::string> endpoints;
    uint64_t nowSec = m_nowSecProvider();
    for (const auto& [ep, w] : m_workerMap) {
        // 检查心跳是否超时
        if (!w.online || (nowSec - w.lastHeartbeatSec >= m_heartbeatTimeoutSec)) {
            endpoints.push_back(w.endpoint);
        }
    }
    return endpoints;
}

/**
 * @brief 检查 Worker 是否在线
 *
 * @param endpoint Worker 地址
 * @return true 在线，false 离线或不存在
 */
bool JobRuntime::IsWorkerOnlineLocked(const std::string& endpoint) {
    auto iter = m_workerMap.find(endpoint);
    if (iter == m_workerMap.end()) return false;
    uint64_t nowSec = m_nowSecProvider();
    return iter->second.online && (nowSec - iter->second.lastHeartbeatSec < m_heartbeatTimeoutSec);
}

/**
 * @brief 转换 WorkerRecord 为 WorkerSnapshot
 *
 * @param worker Worker 记录
 * @return Worker 快照
 */
WorkerSnapshot JobRuntime::ToWorkerSnapshotLocked(const WorkerRecord& worker) const {
    WorkerSnapshot snapshot;
    snapshot.endpoint = worker.endpoint;
    snapshot.online = worker.online;
    snapshot.lastHeartbeatMs = worker.lastHeartbeatSec * 1000;
    return snapshot;
}

/**
 * @brief 确保文件所在目录存在
 *
 * 递归创建目录。
 *
 * @param filePath 文件路径
 * @return true 成功，false 失败
 */
bool JobRuntime::EnsureDirectoryExists(const std::string& filePath) {
    size_t pos = filePath.find_last_of("/\\");
    if (pos == std::string::npos) {
        return true;  // 没有目录部分
    }

    std::string dirPath = filePath.substr(0, pos);

    try {
        std::filesystem::create_directories(dirPath);
        return true;
    } catch (const std::exception& e) {
        LOG(ERROR) << "Failed to create directory " << dirPath << ": " << e.what();
        return false;
    }
}

}  // namespace dcp
