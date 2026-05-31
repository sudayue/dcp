/**
 * @file JobRuntime.cpp
 * @brief 作业运行时管理实现
 */

#include "JobRuntime.h"

#include <ctime>

#include <butil/time.h>
#include "bthread/mutex.h"
#include "bthread/rwlock.h"
#include "utils/uuid.h"
#include "utils/log.h"

namespace dcp {
namespace {

std::string GenerateUuid() {
    return dcp::generate_uuid_v4();
}

double ProgressForState(JobState state) {
    switch (state) {
        case JobState::kSuccess:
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
    bthread_mutex_init(&m_callbackMutex, nullptr);
}

JobRuntime::~JobRuntime() {
    bthread_rwlock_destroy(&m_jobRwMutex);
    bthread_mutex_destroy(&m_callbackMutex);
}

bool JobRuntime::Init() {
    INFOLOG("JobRuntime initialized");
    return true;
}

void JobRuntime::CreateJob(const std::string& algorithm,
                           const std::string& payloadJson,
                           dcp::v1::JobResponse* response) {
    bthread::RWLockWrGuard lock(m_jobRwMutex);

    JobRecord job;
    job.jobId = GenerateUuid();
    job.algorithm = algorithm;
    job.payloadJson = payloadJson;
    job.state = JobState::kRunning;

    m_jobMap[job.jobId] = job;

    response->set_code(0);
    response->set_message("ok");
    response->set_job_id(job.jobId);
    response->set_status(JobStateToString(job.state));
}

void JobRuntime::CreateJobSync(const std::string& algorithm,
                                const std::string& payloadJson,
                                std::string* jobId,
                                JobCompletionCallback callback) {
    std::string newJobId = GenerateUuid();

    {
        bthread::RWLockWrGuard lock(m_jobRwMutex);
        JobRecord job;
        job.jobId = newJobId;
        job.algorithm = algorithm;
        job.payloadJson = payloadJson;
        job.state = JobState::kRunning;
        m_jobMap[newJobId] = job;
    }

    {
        bthread_mutex_lock(&m_callbackMutex);
        m_completionCallbacks.emplace(newJobId, std::move(callback));
        bthread_mutex_unlock(&m_callbackMutex);
    }

    *jobId = newJobId;
}

std::string JobRuntime::GetJobAlgorithm(const std::string& jobId) const {
    bthread::RWLockRdGuard lock(m_jobRwMutex);
    auto iter = m_jobMap.find(jobId);
    if (iter == m_jobMap.end()) return "";
    return iter->second.algorithm;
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

    switch (job.state) {
        case JobState::kSuccess:
            response->mutable_result()->CopyFrom(job.result);
            break;
        default:
            break;
    }
}

const std::string* JobRuntime::GetJobPayloadJson(const std::string& jobId) const {
    bthread::RWLockRdGuard lock(m_jobRwMutex);
    auto iter = m_jobMap.find(jobId);
    if (iter == m_jobMap.end()) return nullptr;
    return &iter->second.payloadJson;
}

void JobRuntime::CompleteJob(const std::string& jobId,
                              const dcp::plugin::v1::AlgorithmResult& result,
                              const std::string& message,
                              bool success) {
    JobState state = success ? JobState::kSuccess : JobState::kFailed;

    // 统一防重入检查：sync 和 async 路径共享，保证 CompleteJob 对任意 job 最多生效一次
    {
        bthread::RWLockRdGuard lock(m_jobRwMutex);
        auto it = m_jobMap.find(jobId);
        if (it == m_jobMap.end()) {
            WARNLOG("CompleteJob: job not found: %s", jobId.c_str());
            return;
        }
        if (it->second.state != JobState::kRunning) {
            WARNLOG("CompleteJob: job already completed: %s", jobId.c_str());
            return;
        }
    }

    // 查找回调（sync job）：erase 保证 move 后回调只调用一次
    JobCompletionCallback callback;
    {
        bthread_mutex_lock(&m_callbackMutex);
        auto it = m_completionCallbacks.find(jobId);
        if (it != m_completionCallbacks.end()) {
            callback = std::move(it->second);
            m_completionCallbacks.erase(it);
        }
        bthread_mutex_unlock(&m_callbackMutex);
    }

    if (callback) {
        // sync job 路径：回调直达，结果不写入 m_jobMap 缓存
        callback(state, result, message);

        // 回调完成后清理 m_jobMap 中的 job 记录
        // sync job 不入 m_completedJobIds，不参与驱逐
        bthread::RWLockWrGuard lock(m_jobRwMutex);
        m_jobMap.erase(jobId);
        return;
    }

    // async job 路径：写入 m_jobMap 缓存
    bthread::RWLockWrGuard lock(m_jobRwMutex);

    auto jobIter = m_jobMap.find(jobId);
    if (jobIter == m_jobMap.end()) {
        // 防御路径：sync job 首次 CompleteJob 回调后已 erase，二次进入时落此分支
        WARNLOG("CompleteJob: job disappeared before write lock: %s", jobId.c_str());
        return;
    }

    JobRecord& job = jobIter->second;
    job.state = state;
    job.result.CopyFrom(result);
    job.message = message;
    job.completedAtMs = butil::gettimeofday_ms();

    m_completedJobIds.push_back(jobId);

    INFOLOG("Job completed: id=%s, state=%s", jobId.c_str(), JobStateToString(state));

    EvictCompletedJobsInternal();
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
    if (m_maxCompletedJobs == 0) return;

    while (m_completedJobIds.size() > m_maxCompletedJobs) {
        std::string evictId = m_completedJobIds.front();
        m_completedJobIds.pop_front();

        auto it = m_jobMap.find(evictId);
        if (it != m_jobMap.end()) {
            if (IsJobTerminal(it->second.state)) {
                m_jobMap.erase(it);
                DBGLOG("Evicted completed job: id=%s", evictId.c_str());
            }
        }
    }
}

}  // namespace dcp
