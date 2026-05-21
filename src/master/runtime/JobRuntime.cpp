/**
 * @file JobRuntime.cpp
 * @brief 作业运行时管理实现
 *
 * 统一管理 Job/Worker 的运行时状态。
 *
 * @section job_runtime_impl_jobs 作业存储
 *
 * CreateJob、CompleteJob、QueryJob 等在 bthread_rwlock 下维护内存中的 Job 记录与状态机。
 *
 * @section job_runtime_impl_workers Worker 注册与列表
 *
 * RegisterWorker/UnregisterWorker 更新内存表，并同步写入 m_workerListPath（供 Master 侧
 * brpc file:// 命名服务发现 Worker endpoint）。相关实现见「Worker 操作」「Worker 文件管理」分段。
 *
 * @section job_runtime_impl_algorithm_routing 按算法路由
 *
 * 支持按算法维护独立 Worker 列表文件（workers.<algorithm>.list），与 Master 配置及
 * 调度策略配合；见源文件后部「按算法分文件路由」分段。
 */

#include "JobRuntime.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>

#include "utils/uuid.h"

#include <butil/time.h>
#include "bthread/mutex.h"
#include "bthread/rwlock.h"
#include "model/JobModel.h"
#include "utils/log.h"

namespace dcp {

namespace {

std::string GenerateUuid() {
    return dcp::generate_uuid_v4();
}

/**
 * @brief 校验算法名仅含安全字符
 *
 * 算法名用于构建文件名 workers.<algorithm>.list，必须限制字符集防止路径穿越。
 * 允许：字母、数字、连字符、下划线、点号。
 */
bool IsSafeAlgorithmName(const std::string& name) {
    if (name.empty()) return false;
    for (char c : name) {
        if (!std::isalnum(static_cast<unsigned char>(c)) && c != '-' && c != '_' && c != '.') {
            return false;
        }
    }
    return true;
}

double ProgressForState(JobState state) {
    switch (state) {
        case JobState::kRef:
        case JobState::kData:
        case JobState::kFailed:
            return 100.0;
        case JobState::kRunning:
        default:
            return 50.0;
    }
}

}  // namespace

JobRuntime::JobRuntime() {
    bthread_rwlock_init(&m_jobRwMutex, nullptr);
    bthread_mutex_init(&m_workerFileMutex, nullptr);
    bthread_mutex_init(&m_waitMutex, nullptr);
    bthread_cond_init(&m_waitCond, nullptr);
}

JobRuntime::~JobRuntime() {
    bthread_rwlock_destroy(&m_jobRwMutex);
    bthread_mutex_destroy(&m_workerFileMutex);
    bthread_cond_destroy(&m_waitCond);
    bthread_mutex_destroy(&m_waitMutex);
}

bool JobRuntime::Init(const std::string& workerListPath) {
    m_workerListPath = workerListPath;

    // 本地模式（空路径）不需要创建 workers.list 文件
    if (workerListPath.empty()) {
        INFOLOG("JobRuntime initialized in local mode (no worker list)");
        return true;
    }

    if (!EnsureDirectoryExists(workerListPath)) {
        ERRLOG("Failed to create directory for worker list: %s", workerListPath.c_str());
        return false;
    }

    std::ofstream file(workerListPath, std::ios::app);
    if (!file.is_open()) {
        ERRLOG("Failed to create worker list file: %s", workerListPath.c_str());
        return false;
    }

    INFOLOG("JobRuntime initialized: worker_list=%s", workerListPath.c_str());
    return true;
}

void JobRuntime::CreateJob(const std::string& algorithm,
                           const std::string& payloadJson,
                           dcp::v1::SubmitJobResponse* response) {
    bthread::RWLockWrGuard lock(m_jobRwMutex);

    JobRecord job;
    job.jobId = GenerateUuid();
    job.algorithm = algorithm;
    job.payloadJson = payloadJson;
    job.state = JobState::kRunning;
    job.message.clear();
    job.result.Clear();

    m_jobMap[job.jobId] = job;

    response->set_code(0);
    response->set_message("ok");
    response->set_job_id(job.jobId);
    response->set_status(JobStateToString(job.state));
}

std::string JobRuntime::GetJobAlgorithm(const std::string& jobId) const {
    bthread::RWLockRdGuard lock(m_jobRwMutex);
    auto iter = m_jobMap.find(jobId);
    if (iter == m_jobMap.end()) {
        return "";
    }
    return iter->second.algorithm;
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

bool JobRuntime::HasAlgorithm(const std::string& algorithm) const {
    std::lock_guard<bthread_mutex_t> lock(m_workerFileMutex);
    for (const auto& pair : m_workerAlgorithms) {
        for (const auto& algo : pair.second) {
            if (algo == algorithm) {
                return true;
            }
        }
    }
    return false;
}

void JobRuntime::QueryJob(const std::string& jobId,
                          dcp::v1::QueryJobResponse* response) {
    bthread::RWLockRdGuard lock(m_jobRwMutex);

    auto iter = m_jobMap.find(jobId);
    if (iter == m_jobMap.end()) {
        response->set_code(static_cast<int>(ErrorCode::kNotFound));
        response->set_message("job_id not found");
        response->set_found(false);
        return;
    }

    const JobRecord& job = iter->second;
    response->set_code(0);
    response->set_message(job.message);
    response->set_found(true);
    response->set_job_id(job.jobId);
    response->set_status(JobStateToString(job.state));
    response->set_progress(ProgressForState(job.state));

    // 根据 JobState 设置 result
    switch (job.state) {
        case JobState::kRef:
        case JobState::kData:
            response->mutable_result()->CopyFrom(job.result);
            break;
        default:
            // kRunning/kFailed 无结果
            break;
    }
}

const std::string* JobRuntime::GetJobPayloadJson(const std::string& jobId) const {
    bthread::RWLockRdGuard lock(m_jobRwMutex);
    auto iter = m_jobMap.find(jobId);
    if (iter == m_jobMap.end()) {
        return nullptr;
    }
    return &iter->second.payloadJson;
}

void JobRuntime::SetJobResult(const std::string& jobId,
                               JobState state,
                               const dcp::plugin::v1::AlgorithmResult& result,
                               const std::string& message) {
    {
        bthread::RWLockWrGuard lock(m_jobRwMutex);

        auto jobIter = m_jobMap.find(jobId);
        if (jobIter == m_jobMap.end()) {
            WARNLOG("SetJobResult: job not found: %s", jobId.c_str());
            return;
        }

        JobRecord& job = jobIter->second;
        // 只允许从 kRunning 转换到终态
        if (job.state != JobState::kRunning) {
            WARNLOG("SetJobResult: job already completed: %s", jobId.c_str());
            return;
        }

        // 验证状态只能是终态
        if (state == JobState::kRunning) {
            WARNLOG("SetJobResult: cannot set to kRunning: %s", jobId.c_str());
            return;
        }

        job.state = state;
        job.result.CopyFrom(result);
        job.message = message;
        job.completedAtMs = butil::gettimeofday_ms();

        // 记录到已完成队列
        m_completedJobIds.push_back(jobId);

        INFOLOG("Job completed: id=%s, state=%s", jobId.c_str(), JobStateToString(state));

        // 触发淘汰
        EvictCompletedJobsInternal();
    }
    // 写锁释放后，通知等待者
    {
        bthread_mutex_lock(&m_waitMutex);
        m_completedJobSet.insert(jobId);
        bthread_mutex_unlock(&m_waitMutex);
    }
    bthread_cond_broadcast(&m_waitCond);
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
            const std::string& algo = request.supported_algorithms(i);
            if (!IsSafeAlgorithmName(algo)) {
                response->set_code(static_cast<int>(ErrorCode::kInvalidArgument));
                response->set_message("unsafe algorithm name: " + algo);
                return;
            }
            algorithms.push_back(algo);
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

size_t JobRuntime::GetWorkerCount() const {
    std::lock_guard<bthread_mutex_t> lock(m_workerFileMutex);
    return m_workerAlgorithms.size();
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
    // 算法名已在 Worker 注册时校验，此处为纵深防御
    if (!IsSafeAlgorithmName(algorithm)) {
        ERRLOG("Unsafe algorithm name rejected: %s", algorithm.c_str());
        return "";
    }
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

// ==================== 作业淘汰 ====================

void JobRuntime::SetMaxCompletedJobs(size_t maxJobs) {
    bthread::RWLockWrGuard lock(m_jobRwMutex);
    m_maxCompletedJobs = maxJobs;
    EvictCompletedJobsInternal();
}

size_t JobRuntime::GetCompletedJobCount() const {
    bthread::RWLockRdGuard lock(m_jobRwMutex);
    return m_completedJobIds.size();
}

size_t JobRuntime::GetJobCount() const {
    bthread::RWLockRdGuard lock(m_jobRwMutex);
    return m_jobMap.size();
}

void JobRuntime::EvictCompletedJobs() {
    bthread::RWLockWrGuard lock(m_jobRwMutex);
    EvictCompletedJobsInternal();
}

void JobRuntime::EvictCompletedJobsInternal() {
    // m_maxCompletedJobs == 0 表示不限制
    if (m_maxCompletedJobs == 0) {
        return;
    }

    while (m_completedJobIds.size() > m_maxCompletedJobs) {
        std::string evictId = m_completedJobIds.front();
        m_completedJobIds.pop_front();

        auto it = m_jobMap.find(evictId);
        if (it != m_jobMap.end()) {
            // 仅淘汰已完成的作业，跳过仍在运行的
            if (IsJobTerminal(it->second.state)) {
                m_jobMap.erase(it);
                DBGLOG("Evicted completed job: id=%s", evictId.c_str());
            }
        }

        // 同步清理等待通知集合（m_waitMutex 保护，与 WaitForJobCompletion 一致）
        {
            bthread_mutex_lock(&m_waitMutex);
            m_completedJobSet.erase(evictId);
            bthread_mutex_unlock(&m_waitMutex);
        }
    }
}

// ==================== 作业等待 ====================

bool JobRuntime::WaitForJobCompletion(const std::string& jobId, int64_t timeoutMs) {
    // 先快速检查：作业是否已完成
    {
        bthread_mutex_lock(&m_waitMutex);
        if (m_completedJobSet.count(jobId)) {
            bthread_mutex_unlock(&m_waitMutex);
            return true;
        }
        bthread_mutex_unlock(&m_waitMutex);
    }

    if (timeoutMs <= 0) {
        return false;
    }

    // 计算绝对超时时间
    // 注意：bthread_cond_timedwait 底层使用 pthread_cond_timedwait，仅支持 CLOCK_REALTIME。
    // NTP 时钟大幅跳变时可能导致等待时间异常（提前唤醒或长时间阻塞）。
    struct timespec abstime;
    clock_gettime(CLOCK_REALTIME, &abstime);
    abstime.tv_sec += timeoutMs / 1000;
    abstime.tv_nsec += (timeoutMs % 1000) * 1000000;
    if (abstime.tv_nsec >= 1000000000L) {
        abstime.tv_sec += 1;
        abstime.tv_nsec -= 1000000000L;
    }

    bthread_mutex_lock(&m_waitMutex);
    while (!m_completedJobSet.count(jobId)) {
        int rc = bthread_cond_timedwait(&m_waitCond, &m_waitMutex, &abstime);
        if (rc == ETIMEDOUT) {
            bthread_mutex_unlock(&m_waitMutex);
            return false;
        }
    }
    bthread_mutex_unlock(&m_waitMutex);
    return true;
}

}  // namespace dcp
