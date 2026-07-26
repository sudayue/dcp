/**
 * @file WorkerSnapshotReporter.cpp
 * @brief Worker 一致性快照后台上报器实现
 */

#include "WorkerSnapshotReporter.h"

#include <algorithm>
#include <cerrno>
#include <utility>

#include "Log/Log.h"

namespace dcp {

WorkerSnapshotReporter::WorkerSnapshotReporter(std::string endpoint, std::string workerInstanceId,
                                               WorkerSnapshotReporterOptions options, CaptureFunction capture,
                                               RegisterWorkerFunction registerWorker,
                                               ReportWorkerSnapshotFunction reportSnapshot)
    : m_endpoint(std::move(endpoint)),
      m_workerInstanceId(std::move(workerInstanceId)),
      m_options(std::move(options)),
      m_capture(std::move(capture)),
      m_registerWorker(std::move(registerWorker)),
      m_reportSnapshot(std::move(reportSnapshot))
{
    m_options.debounce = std::max(std::chrono::milliseconds(0), m_options.debounce);
    m_options.heartbeatInterval = std::max(std::chrono::milliseconds(1), m_options.heartbeatInterval);
    m_options.initialBackoff = std::max(std::chrono::milliseconds(1), m_options.initialBackoff);
    m_options.maxBackoff = std::max(m_options.initialBackoff, m_options.maxBackoff);
}

WorkerSnapshotReporter::~WorkerSnapshotReporter()
{
    Stop();
}

bool WorkerSnapshotReporter::Start()
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    if (m_started) {
        return true;
    }
    m_stopping = false;
    if (bthread_start_background(&m_bthread, nullptr, &WorkerSnapshotReporter::ReporterRoutine, this) != 0) {
        return false;
    }
    m_started = true;
    return true;
}

void WorkerSnapshotReporter::Notify()
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    if (m_stopping) {
        return;
    }
    m_pending = true;
    m_condition.notify_one();
}

void WorkerSnapshotReporter::Stop()
{
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        if (!m_started) {
            return;
        }
        m_stopping = true;
        m_condition.notify_all();
    }
    bthread_join(m_bthread, nullptr);
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    m_started = false;
    m_pending = false;
}

void WorkerSnapshotReporter::SetPermanentFailureCallback(PermanentFailureCallback callback)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    m_permanentFailureCallback = std::move(callback);
}

void WorkerSnapshotReporter::SetMasterEpochCallback(MasterEpochCallback callback)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    m_masterEpochCallback = std::move(callback);
}

void* WorkerSnapshotReporter::ReporterRoutine(void* argument)
{
    static_cast<WorkerSnapshotReporter*>(argument)->Run();
    return nullptr;
}

void WorkerSnapshotReporter::Run()
{
    std::optional<dcp::v1::ReportWorkerSnapshotRequest> retrySnapshot;
    std::chrono::milliseconds backoff = m_options.initialBackoff;
    while (true) {
        bool triggeredByChange = false;
        if (!retrySnapshot.has_value()) {
            std::unique_lock<bthread::Mutex> lock(m_mutex);
            while (!m_stopping && !m_pending) {
                if (m_condition.wait_for(lock, m_options.heartbeatInterval.count() * 1000) == ETIMEDOUT) {
                    break;
                }
            }
            if (m_stopping) {
                return;
            }
            triggeredByChange = m_pending;
            m_pending = false;
        }
        if (triggeredByChange && WaitInterruptibly(m_options.debounce)) {
            return;
        }
        if (triggeredByChange) {
            std::lock_guard<bthread::Mutex> lock(m_mutex);
            m_pending = false;
        }
        if (!retrySnapshot.has_value()) {
            retrySnapshot = m_capture();
        }

        dcp::v1::ReportWorkerSnapshotResponse response;
        m_reportSnapshot(*retrySnapshot, &response);
        dcp::v1::ReportWorkerSnapshotResponse replayResponse;
        const WorkerRegistrationRecoveryResult recovery = RecoverWorkerRegistrationAndReplay(
            *retrySnapshot, response, m_endpoint, m_workerInstanceId, m_registerWorker, m_reportSnapshot,
            [this]() {
                std::lock_guard<bthread::Mutex> lock(m_mutex);
                return m_stopping;
            },
            &replayResponse);
        if (recovery.status == WorkerRegistrationRecoveryStatus::kRecovered) {
            PublishMasterEpoch(recovery.masterEpoch);
            if (!recovery.snapshotReplayed) {
                return;
            }
            response = std::move(replayResponse);
            if (response.status().code() == dcp::v1::OPERATION_CODE_ALREADY_EXISTS ||
                response.status().code() == dcp::v1::OPERATION_CODE_INVALID_ARGUMENT) {
                PublishPermanentFailure(response.status().message());
                return;
            }
        }
        if (recovery.status == WorkerRegistrationRecoveryStatus::kEndpointOccupied ||
            recovery.status == WorkerRegistrationRecoveryStatus::kSessionConflict ||
            recovery.status == WorkerRegistrationRecoveryStatus::kInvalidSnapshot) {
            PublishPermanentFailure(response.status().message());
            return;
        }
        if (response.status().code() == dcp::v1::OPERATION_CODE_OK) {
            PublishMasterEpoch(response.master_epoch());
            retrySnapshot.reset();
            backoff = m_options.initialBackoff;
            continue;
        }
        WARNLOG("Worker 快照上报失败: revision=%llu message=%s",
                static_cast<unsigned long long>(retrySnapshot->revision()), response.status().message().c_str());
        if (WaitInterruptibly(backoff)) {
            return;
        }
        backoff = std::min(backoff * 2, m_options.maxBackoff);
    }
}

bool WorkerSnapshotReporter::WaitInterruptibly(std::chrono::milliseconds duration)
{
    if (duration <= std::chrono::milliseconds(0)) {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        return m_stopping;
    }
    std::unique_lock<bthread::Mutex> lock(m_mutex);
    if (m_stopping) {
        return true;
    }
    m_condition.wait_for(lock, duration.count() * 1000);
    return m_stopping;
}

void WorkerSnapshotReporter::PublishPermanentFailure(const std::string& message)
{
    PermanentFailureCallback callback;
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        callback = m_permanentFailureCallback;
    }
    if (callback) {
        callback(message);
    }
}

void WorkerSnapshotReporter::PublishMasterEpoch(const std::string& masterEpoch)
{
    if (masterEpoch.empty()) {
        return;
    }
    MasterEpochCallback callback;
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        callback = m_masterEpochCallback;
    }
    if (callback) {
        callback(masterEpoch);
    }
}

}  // namespace dcp
