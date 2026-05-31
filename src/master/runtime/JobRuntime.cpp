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
    bthread_mutex_init(&m_waitMutex, nullptr);
    bthread_cond_init(&m_waitCond, nullptr);
}

JobRuntime::~JobRuntime() {
    bthread_rwlock_destroy(&m_jobRwMutex);
    bthread_mutex_destroy(&m_waitMutex);
    bthread_cond_destroy(&m_waitCond);
}

bool JobRuntime::Init() {
    INFOLOG("JobRuntime initialized");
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

    m_jobMap[job.jobId] = job;

    response->set_code(0);
    response->set_message("ok");
    response->set_job_id(job.jobId);
    response->set_status(JobStateToString(job.state));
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
        if (job.state != JobState::kRunning) {
            WARNLOG("SetJobResult: job already completed: %s", jobId.c_str());
            return;
        }

        if (state == JobState::kRunning) {
            WARNLOG("SetJobResult: cannot set to kRunning: %s", jobId.c_str());
            return;
        }

        job.state = state;
        job.result.CopyFrom(result);
        job.message = message;
        job.completedAtMs = butil::gettimeofday_ms();

        m_completedJobIds.push_back(jobId);

        INFOLOG("Job completed: id=%s, state=%s", jobId.c_str(), JobStateToString(state));

        EvictCompletedJobsInternal();
    }

    {
        bthread_mutex_lock(&m_waitMutex);
        m_completedJobSet.insert(jobId);
        bthread_mutex_unlock(&m_waitMutex);
    }
    bthread_cond_broadcast(&m_waitCond);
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

        {
            bthread_mutex_lock(&m_waitMutex);
            m_completedJobSet.erase(evictId);
            bthread_mutex_unlock(&m_waitMutex);
        }
    }
}

bool JobRuntime::WaitForJobCompletion(const std::string& jobId, int64_t timeoutMs) {
    {
        bthread_mutex_lock(&m_waitMutex);
        if (m_completedJobSet.count(jobId)) {
            bthread_mutex_unlock(&m_waitMutex);
            return true;
        }
        bthread_mutex_unlock(&m_waitMutex);
    }

    if (timeoutMs <= 0) return false;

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
