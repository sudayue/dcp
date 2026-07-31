/**
 * @file JobEventDispatcher.cpp
 * @brief Worker 有界异步任务事件投递器实现
 */

#include "JobEventDispatcher.h"

#include <algorithm>
#include <cerrno>
#include <utility>

#include "Log/Log.h"
#include "Protocol/StructJson.h"

namespace dcp {
namespace {

/**
 * @brief 将内部 TaskExecutionState 映射为协议层 JobState
 */
dcp::v1::JobState MapToProtoJobState(TaskExecutionState state)
{
    switch (state) {
        case TaskExecutionState::kPending:
            return dcp::v1::JOB_STATE_PENDING;
        case TaskExecutionState::kRunning:
            return dcp::v1::JOB_STATE_RUNNING;
        case TaskExecutionState::kSucceeded:
            return dcp::v1::JOB_STATE_SUCCEEDED;
        case TaskExecutionState::kFailed:
            return dcp::v1::JOB_STATE_FAILED;
        case TaskExecutionState::kUnspecified:
        default:
            return dcp::v1::JOB_STATE_UNSPECIFIED;
    }
}

}  // namespace

JobEventDispatcher::JobEventDispatcher(std::string endpoint, std::string workerInstanceId,
                                       JobEventDispatcherOptions options, SendFunction send)
    : m_endpoint(std::move(endpoint)),
      m_workerInstanceId(std::move(workerInstanceId)),
      m_options(std::move(options)),
      m_send(std::move(send))
{
    m_options.maxPendingJobs = std::max<std::size_t>(1, m_options.maxPendingJobs);
    m_options.retryDelay = std::max(std::chrono::milliseconds(1), m_options.retryDelay);
    m_options.stopFlushBudget = std::max(std::chrono::milliseconds(1), m_options.stopFlushBudget);
    m_options.rpcTimeout =
        std::min(std::max(std::chrono::milliseconds(1), m_options.rpcTimeout), m_options.stopFlushBudget);
}

JobEventDispatcher::~JobEventDispatcher()
{
    Stop();
}

bool JobEventDispatcher::Start()
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    if (m_started) {
        return true;
    }
    m_stopping = false;
    if (bthread_start_background(&m_bthread, nullptr, &JobEventDispatcher::DispatchRoutine, this) != 0) {
        return false;
    }
    m_started = true;
    return true;
}

void JobEventDispatcher::Enqueue(const WorkerTaskEvent& event)
{
    WorkerTaskEvent candidate = event;
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    if (m_stopping) {
        ++m_droppedEvents;
        return;
    }
    const auto existing = m_pendingByJob.find(candidate.jobId);
    if (existing != m_pendingByJob.end()) {
        if (candidate.eventRevision <= existing->second.eventRevision ||
            (IsTerminal(existing->second.state) && !IsTerminal(candidate.state))) {
            ++m_droppedEvents;
            return;
        }
        existing->second = std::move(candidate);
        ++m_coalescedEvents;
        m_condition.notify_one();
        return;
    }
    if (!TryMakeRoomNoLock(IsTerminal(candidate.state))) {
        ++m_droppedEvents;
        return;
    }
    m_order.push_back(candidate.jobId);
    m_pendingByJob.emplace(candidate.jobId, std::move(candidate));
    m_condition.notify_one();
}

void JobEventDispatcher::Stop()
{
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        if (!m_started) {
            return;
        }
        m_stopping = true;
        m_stopDeadline = std::chrono::steady_clock::now() + m_options.stopFlushBudget;
        m_condition.notify_all();
    }
    bthread_join(m_bthread, nullptr);
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    if (!m_pendingByJob.empty()) {
        WARNLOG("Worker 停止时仍有 %zu 个任务事件未投递", m_pendingByJob.size());
        m_droppedEvents += m_pendingByJob.size();
        m_pendingByJob.clear();
        m_order.clear();
    }
    m_started = false;
}

JobEventDispatcherStats JobEventDispatcher::CaptureStats() const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return {m_coalescedEvents, m_droppedEvents, m_pendingByJob.size()};
}

bool JobEventDispatcher::IsTerminal(TaskExecutionState state)
{
    return state == TaskExecutionState::kSucceeded || state == TaskExecutionState::kFailed;
}

void* JobEventDispatcher::DispatchRoutine(void* argument)
{
    static_cast<JobEventDispatcher*>(argument)->Run();
    return nullptr;
}

void JobEventDispatcher::Run()
{
    while (true) {
        WorkerTaskEvent event;
        std::chrono::milliseconds sendTimeout = m_options.rpcTimeout;
        {
            std::unique_lock<bthread::Mutex> lock(m_mutex);
            while (m_order.empty() && !m_stopping) {
                m_condition.wait(lock);
            }
            if (m_order.empty() || (m_stopping && std::chrono::steady_clock::now() >= m_stopDeadline)) {
                return;
            }
            const std::string jobId = std::move(m_order.front());
            m_order.pop_front();
            const auto pending = m_pendingByJob.find(jobId);
            if (pending == m_pendingByJob.end()) {
                continue;
            }
            event = std::move(pending->second);
            m_pendingByJob.erase(pending);
            if (m_stopping) {
                const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
                    m_stopDeadline - std::chrono::steady_clock::now());
                if (remaining <= std::chrono::milliseconds(0)) {
                    return;
                }
                sendTimeout = std::min(sendTimeout, remaining);
            }
        }

        dcp::v1::ReportJobEventResponse response;
        m_send(BuildRequest(event), &response, sendTimeout);
        if (response.status().code() == dcp::v1::OPERATION_CODE_OK ||
            response.status().code() == dcp::v1::OPERATION_CODE_NOT_SUPPORTED) {
            continue;
        }

        std::unique_lock<bthread::Mutex> lock(m_mutex);
        if (m_stopping) {
            ++m_droppedEvents;
            continue;
        }
        const auto newer = m_pendingByJob.find(event.jobId);
        if (newer == m_pendingByJob.end()) {
            if (TryMakeRoomNoLock(IsTerminal(event.state))) {
                m_order.push_front(event.jobId);
                m_pendingByJob.emplace(event.jobId, std::move(event));
            } else {
                ++m_droppedEvents;
            }
        } else {
            ++m_coalescedEvents;
        }
        m_condition.wait_for(lock, m_options.retryDelay.count() * 1000);
    }
}

bool JobEventDispatcher::TryMakeRoomNoLock(bool incomingTerminal)
{
    if (m_pendingByJob.size() < m_options.maxPendingJobs) {
        return true;
    }
    if (!incomingTerminal) {
        return false;
    }
    for (auto order = m_order.begin(); order != m_order.end(); ++order) {
        const auto pending = m_pendingByJob.find(*order);
        if (pending != m_pendingByJob.end() && !IsTerminal(pending->second.state)) {
            m_pendingByJob.erase(pending);
            m_order.erase(order);
            ++m_droppedEvents;
            return true;
        }
    }
    return false;
}

dcp::v1::ReportJobEventRequest JobEventDispatcher::BuildRequest(const WorkerTaskEvent& event) const
{
    dcp::v1::ReportJobEventRequest request;
    request.set_endpoint(m_endpoint);
    request.set_worker_instance_id(m_workerInstanceId);
    request.set_job_id(event.jobId);
    request.set_event_revision(event.eventRevision);
    request.set_state(MapToProtoJobState(event.state));
    request.set_progress_percent(event.progressPercent);
    ParseJsonToStruct(event.result, request.mutable_result());
    request.set_error_message(event.errorMessage);
    return request;
}

}  // namespace dcp
