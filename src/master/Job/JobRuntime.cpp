/**
 * @file JobRuntime.cpp
 * @brief 作业运行时管理实现
 *
 * 淘汰策略：
 *   - 数量淘汰：CompleteJob 内联，O(1) 逐出最老的已完成作业
 *   - TTL 淘汰：后台 bthread 每 10 秒清理过期作业（兜底）
 */

#include "JobRuntime.h"

#include <cerrno>
#include <ctime>
#include <mutex>

#include <bthread/mutex.h>
#include <bthread/rwlock.h>
#include <butil/time.h>

#include "Log/Log.h"
#include "Base/Uuid.h"

namespace dcp {
namespace {

/// 根据作业状态返回进度百分比（完成态 100，运行态 50）
double ProgressForState(JobState state)
{
    switch (state) {
        case JobState::kSuccess:
        case JobState::kFailed:
            return 100.0;
        case JobState::kRunning:
        default:
            return 50.0;
    }
}

/// 后台淘汰周期（10 秒）：同时处理数量淘汰和 TTL 淘汰
constexpr int64_t kEvictionIntervalUs = 10LL * 1000 * 1000;

}  // namespace

JobRuntime::JobRuntime()
{
    bthread_rwlock_init(&m_jobRwMutex, nullptr);
    bthread_mutex_init(&m_callbackMutex, nullptr);
}

JobRuntime::~JobRuntime()
{
    // 停止标志与条件等待使用同一把锁，确保析构通知不会丢失。
    {
        std::lock_guard<bthread::Mutex> lock(m_ttlWaitMutex);
        m_ttlRunning.store(false, std::memory_order_release);
    }
    m_ttlWaitCv.notify_all();

    // join 保证后台线程不再访问即将析构的作业数据。
    if (m_ttlStarted) {
        bthread_join(m_ttlBthread, nullptr);
    }

    bthread_rwlock_destroy(&m_jobRwMutex);
    bthread_mutex_destroy(&m_callbackMutex);
}

void JobRuntime::CreateJob(const std::string& payloadJson, dcp::v1::JobResponse* response)
{
    // 懒启动后台 TTL 淘汰线程（仅首次 CreateJob 时启动，原子标志保证幂等）
    bool expected = false;
    if (m_ttlRunning.compare_exchange_strong(expected, true)) {
        if (bthread_start_background(&m_ttlBthread, nullptr, &JobRuntime::TtlEvictionRoutine, this) != 0) {
            m_ttlRunning.store(false, std::memory_order_release);
            ERRLOG("无法启动 TTL 淘汰 bthread，TTL 淘汰已禁用");
        } else {
            m_ttlStarted = true;
        }
    }

    // UUID 生成在锁外执行，减少写锁持有时间
    std::string jobId = GenerateUuidV4();

    bthread::RWLockWrGuard lock(m_jobRwMutex);

    // C++11: try_emplace 不可用，使用 find + emplace 等效实现
    auto it = m_jobMap.find(jobId);
    if (it == m_jobMap.end()) {
        it = m_jobMap.emplace(jobId, JobRecord()).first;
    }
    JobRecord& job = it->second;
    job.jobId = std::move(jobId);
    job.payloadJson = payloadJson;
    job.state = JobState::kRunning;

    response->set_code(0);
    response->set_message("ok");
    response->set_job_id(job.jobId);
    response->set_status(JobStateToString(job.state));
}

void JobRuntime::CreateJobSync(const std::string& payloadJson, std::string* jobId, JobCompletionCallback callback)
{
    std::string newJobId = GenerateUuidV4();

    {
        bthread::RWLockWrGuard lock(m_jobRwMutex);
        JobRecord job;
        job.jobId = newJobId;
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

void JobRuntime::QueryJob(const std::string& jobId, dcp::v1::QueryJobResponse* response)
{
    bthread::RWLockRdGuard lock(m_jobRwMutex);

    auto iter = m_jobMap.find(jobId);
    if (iter == m_jobMap.end()) {
        response->set_code(static_cast<int>(ErrorCode::kNotFound));
        response->set_message("job_id 不存在");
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
            response->mutable_result()->CopyFrom(job.result.result());
            break;
        default:
            break;
    }
}

void JobRuntime::CompleteJob(const std::string& jobId, const dcp::plugin::v1::AlgorithmResult& result,
                             const std::string& message, bool success)
{
    JobState state = success ? JobState::kSuccess : JobState::kFailed;

    // 查找回调（sync job）：erase 保证 move 后 move-from 为空，从而只调用一次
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
        // sync job 不入 m_completedJobIds，不参与淘汰
        bthread::RWLockWrGuard lock(m_jobRwMutex);
        m_jobMap.erase(jobId);
        return;
    }

    // async job 路径：写入 m_jobMap 缓存
    bthread::RWLockWrGuard lock(m_jobRwMutex);

    auto jobIter = m_jobMap.find(jobId);
    if (jobIter == m_jobMap.end()) {
        WARNLOG("作业不存在：%s", jobId.c_str());
        return;
    }

    JobRecord& job = jobIter->second;
    if (job.state != JobState::kRunning) {
        WARNLOG("作业已经完成：%s", jobId.c_str());
        return;
    }

    job.state = state;
    job.result.CopyFrom(result);
    job.message = message;
    job.completedAtMs = butil::gettimeofday_ms();

    m_completedJobIds.push_back(jobId);

    INFOLOG("作业已完成：id=%s state=%s", jobId.c_str(), JobStateToString(state));

    // 淘汰由后台 TtlEvictionRoutine 统一处理（数量 + TTL），
    // 避免在热路径中持有写锁执行淘汰导致读锁饥饿。
}

// ==================== 作业淘汰 ====================

void JobRuntime::SetMaxCompletedJobs(size_t maxJobs)
{
    bthread::RWLockWrGuard lock(m_jobRwMutex);
    m_maxCompletedJobs = maxJobs;
    EvictCompletedJobsInternal();
}

void JobRuntime::SetJobTtlMs(int64_t ttlMs)
{
    bthread::RWLockWrGuard lock(m_jobRwMutex);
    m_jobTtlMs = ttlMs;
}

size_t JobRuntime::GetCompletedJobCount() const
{
    bthread::RWLockRdGuard lock(m_jobRwMutex);
    return m_completedJobIds.size();
}

size_t JobRuntime::GetJobCount() const
{
    bthread::RWLockRdGuard lock(m_jobRwMutex);
    return m_jobMap.size();
}

void JobRuntime::EvictCompletedJobs()
{
    bthread::RWLockWrGuard lock(m_jobRwMutex);
    EvictCompletedJobsInternal();
}

void JobRuntime::EvictCompletedJobsInternal()
{
    if (m_maxCompletedJobs == 0)
        return;

    while (m_completedJobIds.size() > m_maxCompletedJobs) {
        std::string evictId = m_completedJobIds.front();
        m_completedJobIds.pop_front();

        auto it = m_jobMap.find(evictId);
        if (it != m_jobMap.end() && IsJobTerminal(it->second.state)) {
            m_jobMap.erase(it);
            DBGLOG("按数量淘汰已完成作业：id=%s", evictId.c_str());
        }
    }
}

void JobRuntime::EvictExpiredJobsInternal(int64_t nowMs)
{
    if (m_jobTtlMs <= 0)
        return;

    const int64_t deadline = nowMs - m_jobTtlMs;

    // m_completedJobIds 按完成时间有序（FIFO），从最老的开始检查
    while (!m_completedJobIds.empty()) {
        const std::string& frontId = m_completedJobIds.front();
        auto it = m_jobMap.find(frontId);
        if (it == m_jobMap.end()) {
            // 已被数量淘汰移除，清理残留 ID
            m_completedJobIds.pop_front();
            continue;
        }
        if (it->second.completedAtMs >= deadline) {
            break;  // 队首未过期，后续的更新，无需继续
        }
        m_jobMap.erase(it);
        m_completedJobIds.pop_front();
        DBGLOG("按 TTL 淘汰过期作业：id=%s", frontId.c_str());
    }
}

void* JobRuntime::TtlEvictionRoutine(void* arg)
{
    auto* self = static_cast<JobRuntime*>(arg);

    while (true) {
        std::unique_lock<bthread::Mutex> waitLock(self->m_ttlWaitMutex);
        if (!self->m_ttlRunning.load(std::memory_order_acquire)) {
            break;
        }

        const int waitResult = self->m_ttlWaitCv.wait_for(waitLock, kEvictionIntervalUs);

        if (!self->m_ttlRunning.load(std::memory_order_acquire)) {
            break;
        }
        if (waitResult != ETIMEDOUT) {
            continue;
        }
        waitLock.unlock();

        const int64_t nowMs = butil::gettimeofday_ms();
        bthread::RWLockWrGuard lock(self->m_jobRwMutex);
        // 数量淘汰：移除超额的最老作业
        self->EvictCompletedJobsInternal();
        // TTL 淘汰：移除已过期的作业
        self->EvictExpiredJobsInternal(nowMs);
    }
    return nullptr;
}

}  // namespace dcp
