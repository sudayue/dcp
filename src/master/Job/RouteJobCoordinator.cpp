/**
 * @file RouteJobCoordinator.cpp
 * @brief Master route_key 作业协调与状态投影实现
 */

#include "RouteJobCoordinator.h"

#include <algorithm>
#include <mutex>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "Base/Uuid.h"
#include "Protocol/ProtocolValidation.h"

namespace dcp {

RouteJobCoordinator::RouteJobCoordinator(WorkerDirectory* workerDirectory, DispatchTaskFunction dispatchTask,
                                         CalculateTaskFunction calculateTask, RefreshTaskFunction refreshTask,
                                         std::chrono::milliseconds sweepInterval)
    : m_workerDirectory(workerDirectory),
      m_dispatchTask(std::move(dispatchTask)),
      m_calculateTask(std::move(calculateTask)),
      m_refreshTask(std::move(refreshTask)),
      m_sweepInterval(std::max(std::chrono::milliseconds(1), sweepInterval))
{
}

RouteCalculationResult RouteJobCoordinator::Calculate(const std::string& routeKey, const std::string& payloadJson)
{
    const nlohmann::json payload = nlohmann::json::parse(payloadJson, nullptr, false);
    if (!IsValidRouteKey(routeKey) || payload.is_discarded() || !payload.is_object()) {
        return {dcp::v1::OPERATION_CODE_INVALID_ARGUMENT, "route_key 或 JSON payload 无效", {}};
    }
    const WorkerRouteSelectionResult selection = m_workerDirectory->SelectRouteForTask(routeKey);
    if (!selection.target.has_value()) {
        const bool isMissing = selection.status == WorkerRouteSelectionStatus::kNotFound;
        return {isMissing ? dcp::v1::OPERATION_CODE_NOT_FOUND : dcp::v1::OPERATION_CODE_UNAVAILABLE,
                isMissing ? "route_key 没有可用 Worker" : "支持 route_key 的 Worker 均已满载",
                {}};
    }
    if (!m_calculateTask) {
        return {dcp::v1::OPERATION_CODE_NOT_SUPPORTED, "同步 route 计算 Adapter 未装配", {}};
    }
    return m_calculateTask(*selection.target, routeKey, payloadJson);
}

RouteJobCoordinator::~RouteJobCoordinator()
{
    Stop();
}

RouteJobStartResult RouteJobCoordinator::StartJob(const std::string& routeKey, const std::string& payloadJson)
{
    const nlohmann::json payload = nlohmann::json::parse(payloadJson, nullptr, false);
    if (!IsValidRouteKey(routeKey) || payload.is_discarded() || !payload.is_object()) {
        return {dcp::v1::OPERATION_CODE_INVALID_ARGUMENT, "route_key 或 JSON payload 无效", ""};
    }

    MasterJobRecord record;
    record.jobId = GenerateUuidV4();
    record.routeKey = routeKey;
    record.updatedAt = std::chrono::steady_clock::now();
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        m_jobs.emplace(record.jobId, record);
    }

    const WorkerRouteSelectionResult selection = m_workerDirectory->SelectRouteForTask(routeKey);
    if (!selection.target.has_value()) {
        const dcp::v1::OperationCode code = selection.status == WorkerRouteSelectionStatus::kNotFound
                                                ? dcp::v1::OPERATION_CODE_NOT_FOUND
                                                : dcp::v1::OPERATION_CODE_UNAVAILABLE;
        const std::string message = selection.status == WorkerRouteSelectionStatus::kNotFound
                                        ? "route_key 没有可用 Worker"
                                        : "支持 route_key 的 Worker 均已满载";
        FailJob(record.jobId, message);
        return {code, message, record.jobId};
    }

    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        MasterJobRecord& current = m_jobs.at(record.jobId);
        current.workerEndpoint = selection.target->endpoint;
        current.workerInstanceId = selection.target->workerInstanceId;
    }

    const RouteJobDispatchResult dispatchResult =
        m_dispatchTask(*selection.target, record.jobId, routeKey, payloadJson);
    if (dispatchResult.code != dcp::v1::OPERATION_CODE_OK) {
        FailJob(record.jobId, dispatchResult.message);
        return {dispatchResult.code, dispatchResult.message, record.jobId};
    }
    return {dcp::v1::OPERATION_CODE_OK, "任务已接受", record.jobId};
}

std::optional<MasterJobRecord> RouteJobCoordinator::GetJob(const std::string& jobId)
{
    // 非终态且陈旧的记录：向绑定 Worker 拉取最新状态回填投影，
    // 防止 ReportJobEvent 临时丢失导致查询永久停留在旧状态（如永远 RUNNING）。
    std::string workerEndpoint;
    std::string workerInstanceId;
    bool needRefresh = false;
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        const auto job = m_jobs.find(jobId);
        if (job == m_jobs.end()) {
            return std::nullopt;
        }
        const MasterJobRecord& current = job->second;
        if (m_refreshTask && !IsTerminal(current.state) && !current.workerEndpoint.empty() &&
            (std::chrono::steady_clock::now() - current.updatedAt) >= m_refreshStaleThreshold &&
            m_workerDirectory->IsWorkerAvailable(current.workerEndpoint, current.workerInstanceId)) {
            needRefresh = true;
            workerEndpoint = current.workerEndpoint;
            workerInstanceId = current.workerInstanceId;
        }
    }

    // 刷新 RPC 在锁外执行，避免阻塞其它 Job 的查询与事件应用。
    if (needRefresh) {
        const RefreshTaskResult fresh = m_refreshTask(workerEndpoint, workerInstanceId, jobId);
        if (fresh.fetched) {
            std::lock_guard<bthread::Mutex> lock(m_mutex);
            const auto job = m_jobs.find(jobId);
            if (job != m_jobs.end() && !IsTerminal(job->second.state) &&
                IsValidTransition(job->second.state, fresh.state) &&
                fresh.progressPercent >= job->second.progressPercent) {
                job->second.state = fresh.state;
                job->second.progressPercent = fresh.progressPercent;
                job->second.result.CopyFrom(fresh.result);
                job->second.errorMessage = fresh.errorMessage;
                job->second.updatedAt = std::chrono::steady_clock::now();
            }
        }
    }

    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto job = m_jobs.find(jobId);
    return job == m_jobs.end() ? std::nullopt : std::optional<MasterJobRecord>(job->second);
}

std::size_t RouteJobCoordinator::JobCount() const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_jobs.size();
}

JobEventApplyResult RouteJobCoordinator::ApplyEvent(const dcp::v1::ReportJobEventRequest& request)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto job = m_jobs.find(request.job_id());
    if (job == m_jobs.end()) {
        return {dcp::v1::OPERATION_CODE_NOT_FOUND, "Job 不存在", 0};
    }
    MasterJobRecord& current = job->second;
    if (current.workerEndpoint != request.endpoint() || current.workerInstanceId != request.worker_instance_id()) {
        return {dcp::v1::OPERATION_CODE_INVALID_ARGUMENT, "事件 Worker 实例与 Job 绑定不一致",
                current.acceptedEventRevision};
    }
    if (request.event_revision() <= current.acceptedEventRevision || IsTerminal(current.state)) {
        return {dcp::v1::OPERATION_CODE_ALREADY_EXISTS, "事件已处理或 Job 已进入终态", current.acceptedEventRevision};
    }
    if (!m_workerDirectory->IsWorkerAvailable(request.endpoint(), request.worker_instance_id())) {
        current.state = dcp::v1::JOB_STATE_FAILED;
        current.progressPercent = 100;
        current.errorMessage = "事件来源 Worker 已失效或快照过期";
        current.updatedAt = std::chrono::steady_clock::now();
        return {dcp::v1::OPERATION_CODE_UNAVAILABLE, current.errorMessage, current.acceptedEventRevision};
    }
    if (!IsValidTransition(current.state, request.state()) || request.progress_percent() > 100 ||
        request.progress_percent() < current.progressPercent ||
        (request.state() == dcp::v1::JOB_STATE_FAILED && request.error_message().empty())) {
        return {dcp::v1::OPERATION_CODE_INVALID_ARGUMENT, "Job 状态事件无效", current.acceptedEventRevision};
    }

    current.state = request.state();
    current.progressPercent = request.progress_percent();
    current.result.CopyFrom(request.result());
    current.errorMessage = request.error_message();
    current.acceptedEventRevision = request.event_revision();
    current.updatedAt = std::chrono::steady_clock::now();
    return {dcp::v1::OPERATION_CODE_OK, "事件已应用", current.acceptedEventRevision};
}

void RouteJobCoordinator::FailJobsForWorker(const std::string& endpoint, const std::string& workerInstanceId,
                                            const std::string& errorMessage)
{
    std::vector<std::string> jobIds;
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        for (const auto& job : m_jobs) {
            if (!IsTerminal(job.second.state) && job.second.workerEndpoint == endpoint &&
                job.second.workerInstanceId == workerInstanceId) {
                jobIds.push_back(job.first);
            }
        }
    }
    for (const auto& jobId : jobIds) {
        FailJob(jobId, errorMessage);
    }
}

void RouteJobCoordinator::SweepUnavailableWorkers()
{
    std::vector<MasterJobRecord> activeJobs;
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        for (const auto& job : m_jobs) {
            if (!IsTerminal(job.second.state) && !job.second.workerEndpoint.empty()) {
                activeJobs.push_back(job.second);
            }
        }
    }
    for (const auto& job : activeJobs) {
        if (!m_workerDirectory->IsWorkerAvailable(job.workerEndpoint, job.workerInstanceId)) {
            FailJob(job.jobId, "绑定 Worker 已失效或快照过期");
        }
    }
}

void RouteJobCoordinator::Start()
{
    bool expected = false;
    if (!m_running.compare_exchange_strong(expected, true)) {
        return;
    }
    if (bthread_start_background(&m_sweepBthread, nullptr, &RouteJobCoordinator::SweepRoutine, this) != 0) {
        m_running.store(false);
        return;
    }
    m_sweepStarted = true;
}

void RouteJobCoordinator::Stop()
{
    {
        std::lock_guard<bthread::Mutex> lock(m_waitMutex);
        m_running.store(false, std::memory_order_release);
    }
    m_waitCondition.notify_all();
    if (m_sweepStarted) {
        bthread_join(m_sweepBthread, nullptr);
        m_sweepStarted = false;
    }
}

bool RouteJobCoordinator::IsTerminal(dcp::v1::JobState state)
{
    return state == dcp::v1::JOB_STATE_SUCCEEDED || state == dcp::v1::JOB_STATE_FAILED;
}

bool RouteJobCoordinator::IsValidTransition(dcp::v1::JobState current, dcp::v1::JobState next)
{
    if (next == dcp::v1::JOB_STATE_UNSPECIFIED || IsTerminal(current)) {
        return false;
    }
    if (current == dcp::v1::JOB_STATE_PENDING) {
        return next == dcp::v1::JOB_STATE_PENDING || next == dcp::v1::JOB_STATE_RUNNING || IsTerminal(next);
    }
    return current == dcp::v1::JOB_STATE_RUNNING && (next == dcp::v1::JOB_STATE_RUNNING || IsTerminal(next));
}

void* RouteJobCoordinator::SweepRoutine(void* argument)
{
    auto* coordinator = static_cast<RouteJobCoordinator*>(argument);
    while (coordinator->m_running.load(std::memory_order_acquire)) {
        coordinator->SweepUnavailableWorkers();
        std::unique_lock<bthread::Mutex> lock(coordinator->m_waitMutex);
        coordinator->m_waitCondition.wait_for(lock, static_cast<int64_t>(coordinator->m_sweepInterval.count()) * 1000);
    }
    return nullptr;
}

void RouteJobCoordinator::FailJob(const std::string& jobId, const std::string& errorMessage)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto job = m_jobs.find(jobId);
    if (job == m_jobs.end() || IsTerminal(job->second.state)) {
        return;
    }
    job->second.state = dcp::v1::JOB_STATE_FAILED;
    job->second.progressPercent = 100;
    job->second.errorMessage = errorMessage.empty() ? "任务分发失败" : errorMessage;
    job->second.updatedAt = std::chrono::steady_clock::now();
}

}  // namespace dcp
