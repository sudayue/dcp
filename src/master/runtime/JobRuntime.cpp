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
 * - 文件同步：workers.list 文件供 brpc 命名服务使用，健康检查由 BRPC /health 负责
 */

#include "runtime/JobRuntime.h"

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>

#include <nlohmann/json.hpp>
#include <uuid/uuid.h>

#include "bthread/mutex.h"
#include "bthread/rwlock.h"
#include "model/JobModel.h"
#include "utils/log.h"

namespace dcp {

namespace {

std::string GenerateUuid() {
    uuid_t uuid;
    uuid_generate_random(uuid);
    char buf[37];
    uuid_unparse_lower(uuid, buf);
    return std::string(buf);
}

}  // namespace

// ==================== 构造/析构 ====================

JobRuntime::JobRuntime() {
    bthread_rwlock_init(&m_jobRwMutex, nullptr);
    bthread_mutex_init(&m_workerFileMutex, nullptr);
}

JobRuntime::~JobRuntime() {
    bthread_rwlock_destroy(&m_jobRwMutex);
    bthread_mutex_destroy(&m_workerFileMutex);
}

/**
 * @brief 初始化
 *
 * 创建 Worker 列表文件和目录。
 *
 * @param workerListPath Worker 列表文件路径
 * @return true 成功，false 失败
 */
bool JobRuntime::Init(const std::string& workerListPath) {
    m_workerListPath = workerListPath;

    if (!EnsureDirectoryExists(workerListPath)) {
        ERRLOG("Failed to create directory for worker list: %s", workerListPath.c_str());
        return false;
    }

    {
        std::ofstream file(workerListPath, std::ios::app);
        if (!file.is_open()) {
            ERRLOG("Failed to create worker list file: %s", workerListPath.c_str());
            return false;
        }
    }

    INFOLOG("JobRuntime initialized: worker_list=%s", workerListPath.c_str());
    return true;
}

// ==================== Job/Task 操作 ====================

/**
 * @brief 创建作业及关联任务
 *
 * 流程：
 * 1. 生成唯一的 jobId（UUID）
 * 2. 为每个分片生成 taskId（UUID）和 TaskRecord
 * 3. 创建 JobRecord 并关联任务
 * 4. 填充响应
 *
 * @param algorithm 算法名称
 * @param shardPayloads 分片后的 payload 列表
 * @param shardKeys 各分片的参数标识列表
 * @param[out] response 响应对象
 */
void JobRuntime::CreateJob(
    const std::string& algorithm,
    const std::vector<std::string>& shardPayloads,
    const std::vector<std::string>& shardKeys,
    dcp::v1::SubmitJobResponse* response) {

    if (shardPayloads.size() != shardKeys.size()) {
        ERRLOG("CreateJob: shardPayloads.size(%zu) != shardKeys.size(%zu)", shardPayloads.size(), shardKeys.size());
        response->set_code(static_cast<int>(ErrorCode::kInvalidArgument));
        response->set_message("shardPayloads and shardKeys size mismatch");
        return;
    }

    bthread::RWLockWrGuard lock(m_jobRwMutex);

    const std::string jobId = GenerateUuid();

    JobRecord job;
    job.jobId = jobId;
    job.algorithm = algorithm;
    job.status = JobStatus::kPending;
    job.taskSuccess = 0;
    job.taskFailed = 0;
    job.taskCanceled = 0;
    job.resultRef = "";
    job.taskTotal = static_cast<int>(shardPayloads.size());

    for (size_t i = 0; i < shardPayloads.size(); ++i) {
        const std::string taskId = GenerateUuid();
        job.taskIds.push_back(taskId);

        TaskRecord task;
        task.taskId = taskId;
        task.jobId = jobId;
        task.algorithm = algorithm;
        task.payloadRef = "inline://" + taskId; // payload 内联存储，通过 GetTaskPayload 读取 payloadJson
        task.payloadJson = shardPayloads[i];    // 该分片的完整 JSON 配置
        task.shardKey = shardKeys[i];           // 分片参数标识（如 "freq100_depth10"），不分片时为空字符串
        task.status = TaskStatus::kPending;
        task.errorCode = 0;
        task.resultRef = "";
        task.message = "";

        m_taskMap[taskId] = task;
    }

    m_jobMap[jobId] = job;

    response->set_code(0);
    response->set_job_id(jobId);
    response->set_status("ACCEPTED");
}

std::string JobRuntime::GetTaskAlgorithm(const std::string& taskId) const {
    bthread::RWLockRdGuard lock(m_jobRwMutex);
    auto iter = m_taskMap.find(taskId);
    if (iter == m_taskMap.end()) {
        return "";
    }
    return iter->second.algorithm;
}

std::string JobRuntime::GetTaskShardKey(const std::string& taskId) const {
    bthread::RWLockRdGuard lock(m_jobRwMutex);
    auto iter = m_taskMap.find(taskId);
    if (iter == m_taskMap.end()) {
        return "";
    }
    return iter->second.shardKey;
}

std::vector<std::pair<std::string, int>> JobRuntime::ListAlgorithms() const {
    std::lock_guard<bthread_mutex_t> lock(m_workerFileMutex);
    std::unordered_map<std::string, int> algoCounts;
    for (const auto& pair : m_workerAlgorithms) {
        for (const auto& algo : pair.second) {
            algoCounts[algo]++;
        }
    }
    std::vector<std::pair<std::string, int>> result;
    result.reserve(algoCounts.size());
    for (const auto& pair : algoCounts) {
        result.emplace_back(pair.first, pair.second);
    }
    return result;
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
        WARNLOG("SetTaskRunning: task not found: %s", taskId.c_str());
        return;
    }

    TaskRecord& task = taskIter->second;
    if (task.status != TaskStatus::kPending) {
        WARNLOG("SetTaskRunning: task is not PENDING: %s", taskId.c_str());
        return;
    }

    // 更新任务状态
    task.status = TaskStatus::kRunning;

    // 如果作业是 PENDING，更新为 RUNNING
    auto jobIter = m_jobMap.find(task.jobId);
    if (jobIter != m_jobMap.end() && jobIter->second.status == JobStatus::kPending) {
        jobIter->second.status = JobStatus::kRunning;
    }

    INFOLOG("Task set to RUNNING: %s", taskId.c_str());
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
        WARNLOG("CompleteTask: task not found: %s", taskId.c_str());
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

void JobRuntime::RegisterWorker(
    const dcp::v1::RegisterWorkerRequest& request,
    dcp::v1::RegisterWorkerResponse* response) {

    const std::string& endpoint = request.endpoint();

    if (endpoint.empty()) {
        response->set_code(static_cast<int>(ErrorCode::kInvalidArgument));
        response->set_message("endpoint required");
        return;
    }

    std::vector<std::string> algorithms;
    {
        std::lock_guard<bthread_mutex_t> lock(m_workerFileMutex);
        for (int i = 0; i < request.supported_algorithms_size(); ++i) {
            algorithms.push_back(request.supported_algorithms(i));
        }
        m_workerAlgorithms[endpoint] = algorithms;
    }

    // Write to default workers.list for backward compatibility
    AddWorkerToFile(endpoint);

    // Write to per-algorithm list files
    for (const auto& algo : algorithms) {
        AddWorkerToAlgorithmFile(algo, endpoint);
    }

    response->set_code(0);
    response->set_message("ok");
    response->set_detected_endpoint(endpoint);
    INFOLOG("Worker registered: endpoint=%s, algorithms=%d", endpoint.c_str(),
            static_cast<int>(algorithms.size()));
}

void JobRuntime::UnregisterWorker(
    const dcp::v1::UnregisterWorkerRequest& request,
    dcp::v1::UnregisterWorkerResponse* response) {

    const std::string& endpoint = request.endpoint();

    if (endpoint.empty()) {
        response->set_code(static_cast<int>(ErrorCode::kInvalidArgument));
        response->set_message("endpoint required");
        return;
    }

    if (!RemoveWorkerFromFile(endpoint)) {
        response->set_code(static_cast<int>(ErrorCode::kNotFound));
        response->set_message("worker not found");
        return;
    }

    // Remove from per-algorithm list files
    RemoveWorkerFromAlgorithmFiles(endpoint);

    {
        std::lock_guard<bthread_mutex_t> lock(m_workerFileMutex);
        m_workerAlgorithms.erase(endpoint);
    }

    response->set_code(0);
    response->set_message("ok");
    INFOLOG("Worker unregistered: endpoint=%s", endpoint.c_str());
}

// ==================== 内部方法 ====================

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
    std::vector<std::string> allResultRefs;

    for (const auto& tid : job.taskIds) {
        auto taskIter = m_taskMap.find(tid);
        if (taskIter == m_taskMap.end()) continue;
        const TaskRecord& task = taskIter->second;
        switch (task.status) {
            case TaskStatus::kSuccess:
                ++successCount;
                if (!task.resultRef.empty()) {
                    allResultRefs.push_back(task.resultRef);
                }
                break;
            case TaskStatus::kFailed:    ++failedCount; break;
            case TaskStatus::kCanceled:  ++canceledCount; break;
            case TaskStatus::kRunning:   ++runningCount; break;
            case TaskStatus::kCanceling: ++cancelingCount; break;
            default: break;
        }
    }

    job.taskTotal = static_cast<int>(job.taskIds.size());
    job.taskSuccess = successCount;
    job.taskFailed = failedCount;
    job.taskCanceled = canceledCount;
    job.resultRefs = std::move(allResultRefs);

    int terminalCount = successCount + failedCount + canceledCount;
    if (job.taskTotal > 0 && terminalCount == job.taskTotal) {
        if (canceledCount > 0)     job.status = JobStatus::kCanceled;
        else if (failedCount > 0)  job.status = JobStatus::kFailed;
        else                       job.status = JobStatus::kSuccess;

        if (job.status == JobStatus::kSuccess) {
            if (job.taskTotal == 1) {
                job.resultRef = job.resultRefs.empty() ? "" : job.resultRefs.front();
            } else {
                AggregateResults(job);
            }
        }
        return;
    }

    if (cancelingCount > 0 || job.status == JobStatus::kCanceling) {
        job.status = JobStatus::kCanceling;
        return;
    }

    job.status = (runningCount > 0) ? JobStatus::kRunning : JobStatus::kPending;
}

/**
 * @brief 聚合多分片结果到 result.json
 *
 * 遍历所有分片结果文件，提取每个文件的 tlList 数组元素，
 * 合并到一个统一的 result.json 中。
 *
 * @param job 作业记录（会更新 resultRef）
 */
void JobRuntime::AggregateResults(JobRecord& job) {
    if (job.resultRefs.empty()) return;

    // Read all shard result contents
    std::vector<std::string> shardContents;
    shardContents.reserve(job.resultRefs.size());
    for (const auto& ref : job.resultRefs) {
        std::ifstream ifs(ref);
        if (!ifs.is_open()) continue;
        std::string content((std::istreambuf_iterator<char>(ifs)),
                             std::istreambuf_iterator<char>());
        if (!content.empty()) {
            shardContents.push_back(std::move(content));
        }
    }

    if (shardContents.empty()) return;

    std::string mergedContent;
    bool merged = false;

    // Try plugin merge first
    if (m_pluginLoader && !job.algorithm.empty()) {
        merged = m_pluginLoader->Merge(job.algorithm, shardContents, mergedContent);
    }

    // Fallback: wrap all shard results in a JSON array
    if (!merged) {
        nlohmann::json arr = nlohmann::json::array();
        for (const auto& content : shardContents) {
            auto parsed = nlohmann::json::parse(content, nullptr, false);
            if (!parsed.is_discarded()) {
                arr.push_back(std::move(parsed));
            }
        }
        nlohmann::json wrapper;
        wrapper["jobId"] = job.jobId;
        wrapper["status"] = "SUCCESS";
        wrapper["shards"] = std::move(arr);
        mergedContent = wrapper.dump(2);
    }

    std::filesystem::path dir = std::filesystem::path(job.resultRefs.front()).parent_path();
    std::string ext = (job.algorithm == "bellhop-tl") ? "_tlt.txt" : ".json";
    std::string mergedPath = (dir / ("result" + ext)).string();

    std::ofstream ofs(mergedPath);
    if (ofs.is_open()) {
        ofs << mergedContent;
        job.resultRef = mergedPath;
        INFOLOG("Aggregated %zu shards to %s", job.resultRefs.size(), mergedPath.c_str());
    } else {
        ERRLOG("Failed to write aggregated result: %s", mergedPath.c_str());
    }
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
        ERRLOG("Worker list file not initialized");
        return;
    }

    // 读取现有列表
    auto endpoints = ReadWorkerEndpoints();

    // 检查是否已存在
    if (std::find(endpoints.begin(), endpoints.end(), endpoint) != endpoints.end()) {
        INFOLOG("Worker already in list: %s", endpoint.c_str());
        return;
    }

    // 追加到文件
    std::ofstream file(m_workerListPath, std::ios::app);
    if (file.is_open()) {
        file << endpoint << "\n";
        file.close();
        INFOLOG("Worker added to list: %s", endpoint.c_str());
    } else {
        ERRLOG("Failed to append worker to file: %s", m_workerListPath.c_str());
    }
}

/**
 * @brief 从文件移除 Worker
 *
 * 重写 workers.list 文件，排除指定的 endpoint。
 *
 * @param endpoint Worker 地址
 * @return true 找到并移除，false 未找到
 */
bool JobRuntime::RemoveWorkerFromFile(const std::string& endpoint) {
    std::lock_guard<bthread_mutex_t> lock(m_workerFileMutex);

    if (m_workerListPath.empty()) {
        ERRLOG("Worker list file not initialized");
        return false;
    }

    auto endpoints = ReadWorkerEndpoints();

    auto it = std::find(endpoints.begin(), endpoints.end(), endpoint);
    if (it == endpoints.end()) {
        WARNLOG("Worker not found for removal: %s", endpoint.c_str());
        return false;
    }

    endpoints.erase(it);
    RewriteWorkerFile(endpoints);
    INFOLOG("Worker removed from list: %s", endpoint.c_str());
    return true;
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
        ERRLOG("Failed to open worker list temp file: %s", tempPath.c_str());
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
        ERRLOG("Failed to rename worker list file: %s -> %s", tempPath.c_str(), m_workerListPath.c_str());
    }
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
        return true;
    }

    std::string dirPath = filePath.substr(0, pos);

    try {
        std::filesystem::create_directories(dirPath);
        return true;
    } catch (const std::exception& e) {
        ERRLOG("Failed to create directory %s: %s", dirPath.c_str(), e.what());
        return false;
    }
}

// ==================== 按算法分文件路由 ====================

std::string JobRuntime::GetAlgorithmListPath(const std::string& algorithm) const {
    std::filesystem::path dir = std::filesystem::path(m_workerListPath).parent_path();
    return (dir / ("workers." + algorithm + ".list")).string();
}

void JobRuntime::AddWorkerToAlgorithmFile(const std::string& algorithm,
                                          const std::string& endpoint) {
    std::lock_guard<bthread_mutex_t> lock(m_workerFileMutex);

    std::string listPath = GetAlgorithmListPath(algorithm);
    EnsureDirectoryExists(listPath);

    // Read existing entries
    std::vector<std::string> endpoints;
    {
        std::ifstream ifs(listPath);
        std::string line;
        while (std::getline(ifs, line)) {
            if (!line.empty() && line[0] != '#') {
                endpoints.push_back(line);
            }
        }
    }

    if (std::find(endpoints.begin(), endpoints.end(), endpoint) != endpoints.end()) {
        return;
    }

    std::ofstream ofs(listPath, std::ios::app);
    if (ofs.is_open()) {
        ofs << endpoint << "\n";
        INFOLOG("Worker added to algorithm list: algo=%s, endpoint=%s",
                algorithm.c_str(), endpoint.c_str());
    }
}

void JobRuntime::RemoveWorkerFromAlgorithmFiles(const std::string& endpoint) {
    std::lock_guard<bthread_mutex_t> lock(m_workerFileMutex);

    // Get all algorithms this worker supports
    auto it = m_workerAlgorithms.find(endpoint);
    if (it == m_workerAlgorithms.end()) return;

    for (const auto& algo : it->second) {
        std::string listPath = GetAlgorithmListPath(algo);
        if (!std::filesystem::exists(listPath)) continue;

        std::vector<std::string> endpoints;
        {
            std::ifstream ifs(listPath);
            std::string line;
            while (std::getline(ifs, line)) {
                if (!line.empty() && line[0] != '#' && line != endpoint) {
                    endpoints.push_back(line);
                }
            }
        }

        std::ofstream ofs(listPath, std::ios::trunc);
        if (ofs.is_open()) {
            for (const auto& ep : endpoints) {
                ofs << ep << "\n";
            }
        }
        INFOLOG("Worker removed from algorithm list: algo=%s, endpoint=%s",
                algo.c_str(), endpoint.c_str());
    }
}

}  // namespace dcp
