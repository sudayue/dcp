/**
 * @file JobManager.cpp
 * @brief Master Job 生命周期编排实现
 */

#include "JobManager.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <mutex>
#include <utility>

#include <nlohmann/json.hpp>

#include "Identity/Uuid.h"
#include "Protocol/ProtocolValidation.h"
#include "Worker/WorkerSessionInvalidator.h"

namespace dcp {
namespace {

constexpr auto kMaximumSweepInterval = std::chrono::milliseconds(std::numeric_limits<std::int64_t>::max() / 1000);
constexpr std::size_t kMaximumJobIdGenerationAttempts = 3;

}  // namespace

JobManager::JobManager(JobRegistry& jobRegistry, WorkerRouter& workerRouter, std::chrono::milliseconds sweepInterval,
                       std::chrono::milliseconds refreshStaleThreshold, JobIdGenerator jobIdGenerator)
    : m_jobRegistry(jobRegistry),
      m_workerRouter(workerRouter),
      m_sweepInterval(std::clamp(sweepInterval, std::chrono::milliseconds(1), kMaximumSweepInterval)),
      m_refreshStaleThreshold(std::max(std::chrono::milliseconds(0), refreshStaleThreshold)),
      m_jobIdGenerator(jobIdGenerator ? std::move(jobIdGenerator) : JobIdGenerator([]() { return GenerateUuidV4(); }))
{
}

JobManager::JobManager(JobRegistry& jobRegistry, WorkerRouter& workerRouter,
                       WorkerSessionInvalidator& sessionInvalidator, std::chrono::milliseconds sweepInterval,
                       std::chrono::milliseconds refreshStaleThreshold, JobIdGenerator jobIdGenerator)
    : m_jobRegistry(jobRegistry),
      m_workerRouter(workerRouter),
      m_sessionInvalidator(&sessionInvalidator),
      m_sweepInterval(std::clamp(sweepInterval, std::chrono::milliseconds(1), kMaximumSweepInterval)),
      m_refreshStaleThreshold(std::max(std::chrono::milliseconds(0), refreshStaleThreshold)),
      m_jobIdGenerator(jobIdGenerator ? std::move(jobIdGenerator) : JobIdGenerator([]() { return GenerateUuidV4(); }))
{
}

JobManager::~JobManager()
{
    Stop();
}

RouteJobStartResult JobManager::StartJob(const std::string& routeKey, const std::string& payloadJson)
{
    const nlohmann::json payload = nlohmann::json::parse(payloadJson, nullptr, false);
    if (!IsValidRouteKey(routeKey) || payload.is_discarded() || !payload.is_object()) {
        return {dcp::v1::OPERATION_CODE_INVALID_ARGUMENT, "route_key 或 JSON payload 无效", ""};
    }

    const WorkerRouteSelectionResult selection = m_workerRouter.ResolveRoute(routeKey);
    if (!selection.target.has_value()) {
        const bool routeNotFound = selection.status == WorkerRouteSelectionStatus::kNotFound;
        const dcp::v1::OperationCode errorCode =
            routeNotFound ? dcp::v1::OPERATION_CODE_NOT_FOUND : dcp::v1::OPERATION_CODE_UNAVAILABLE;
        const std::string errorMessage =
            routeNotFound ? "route_key 没有可用 Worker" : "支持 route_key 的 Worker 均已满载";
        const std::optional<std::string> jobId = CreateFailedJob(routeKey, errorMessage);
        if (!jobId.has_value()) {
            return {dcp::v1::OPERATION_CODE_INTERNAL_ERROR, "无法创建 Job 记录", ""};
        }
        return {errorCode, errorMessage, *jobId};
    }

    const std::optional<std::string> jobId = CreatePendingJob(*selection.target, routeKey);
    if (!jobId.has_value()) {
        return {dcp::v1::OPERATION_CODE_INTERNAL_ERROR, "无法创建 Job 记录", ""};
    }

    const RouteJobDispatchResult dispatchResult =
        m_workerRouter.StartTask(*selection.target, *jobId, routeKey, payloadJson);
    if (dispatchResult.code != dcp::v1::OPERATION_CODE_OK) {
        m_jobRegistry.ApplyDispatchFailure(*jobId, dispatchResult.message);
        return {dispatchResult.code, dispatchResult.message, *jobId};
    }
    return {dcp::v1::OPERATION_CODE_OK, "任务已接受", *jobId};
}

std::optional<std::string> JobManager::CreatePendingJob(const WorkerDispatchTarget& target, const std::string& routeKey)
{
    for (std::size_t attempt = 0; attempt < kMaximumJobIdGenerationAttempts; ++attempt) {
        JobRecord record;
        record.jobId = m_jobIdGenerator();
        record.routeKey = routeKey;
        record.workerEndpoint = target.endpoint;
        record.workerInstanceId = target.workerInstanceId;
        record.updatedAt = std::chrono::steady_clock::now();
        if (m_jobRegistry.CreatePendingJob(record)) {
            return record.jobId;
        }
    }
    return std::nullopt;
}

std::optional<std::string> JobManager::CreateFailedJob(const std::string& routeKey, const std::string& errorMessage)
{
    for (std::size_t attempt = 0; attempt < kMaximumJobIdGenerationAttempts; ++attempt) {
        const std::string jobId = m_jobIdGenerator();
        if (m_jobRegistry.CreateFailedJob(jobId, routeKey, errorMessage)) {
            return jobId;
        }
    }
    return std::nullopt;
}

std::optional<MasterJobRecord> JobManager::GetJob(const std::string& jobId)
{
    const auto current = m_jobRegistry.FindJob(jobId);
    if (!current.has_value() || IsTerminal(current->state) || current->workerEndpoint.empty() ||
        (std::chrono::steady_clock::now() - current->updatedAt) < m_refreshStaleThreshold) {
        return current;
    }

    const WorkerDispatchTarget target{current->workerEndpoint, current->workerInstanceId};
    if (!m_workerRouter.IsWorkerAvailable(target)) {
        m_jobRegistry.FailJobsForWorker(target.endpoint, target.workerInstanceId, "绑定 Worker 已失效或快照过期");
        return m_jobRegistry.FindJob(jobId);
    }

    const RefreshTaskResult refreshResult = m_workerRouter.GetTask(target, jobId);
    if (refreshResult.code == dcp::v1::OPERATION_CODE_UNAVAILABLE) {
        const std::string errorMessage =
            refreshResult.message.empty() ? "绑定 Worker 实例已变更" : refreshResult.message;
        m_jobRegistry.FailJobsForWorker(target.endpoint, target.workerInstanceId, errorMessage);
        return m_jobRegistry.FindJob(jobId);
    }
    if (refreshResult.fetched) {
        m_jobRegistry.ApplyWorkerRefresh(jobId, target, refreshResult);
    }
    return m_jobRegistry.FindJob(jobId);
}

std::size_t JobManager::JobCount() const
{
    return m_jobRegistry.JobCount();
}

JobEventApplyResult JobManager::ApplyEvent(const dcp::v1::ReportJobEventRequest& request)
{
    const WorkerDispatchTarget target{request.endpoint(), request.worker_instance_id()};
    return m_jobRegistry.ApplyWorkerEvent(request, m_workerRouter.IsWorkerAvailable(target));
}

void JobManager::FailJobsForWorker(const std::string& endpoint, const std::string& workerInstanceId,
                                   const std::string& errorMessage)
{
    m_jobRegistry.FailJobsForWorker(endpoint, workerInstanceId, errorMessage);
}

void JobManager::SweepUnavailableWorkers()
{
    if (m_sessionInvalidator != nullptr) {
        m_sessionInvalidator->ExpireSessions();
        m_jobRegistry.CleanupTerminalJobs();
        return;
    }

    const WorkerSessionSet activeSessions = m_jobRegistry.ListActiveWorkerSessions();
    WorkerSessionSet unavailableSessions;
    for (const auto& session : activeSessions) {
        if (!m_workerRouter.IsWorkerAvailable({session.endpoint, session.instanceId})) {
            unavailableSessions.insert(session);
        }
    }
    m_jobRegistry.FailJobsForWorkers(unavailableSessions, "绑定 Worker 已失效或快照过期");
}

bool JobManager::Start()
{
    std::lock_guard<bthread::Mutex> lifecycleLock(m_lifecycleMutex);
    if (m_sweepStarted) {
        return true;
    }
    m_running.store(true, std::memory_order_release);
    if (bthread_start_background(&m_sweepBthread, nullptr, &JobManager::SweepRoutine, this) != 0) {
        m_running.store(false, std::memory_order_release);
        return false;
    }
    m_sweepStarted = true;
    return true;
}

void JobManager::Stop()
{
    std::lock_guard<bthread::Mutex> lifecycleLock(m_lifecycleMutex);
    if (!m_sweepStarted) {
        m_running.store(false, std::memory_order_release);
        return;
    }
    {
        std::lock_guard<bthread::Mutex> waitLock(m_waitMutex);
        m_running.store(false, std::memory_order_release);
    }
    m_waitCondition.notify_all();
    bthread_join(m_sweepBthread, nullptr);
    m_sweepStarted = false;
}

bool JobManager::IsTerminal(dcp::v1::JobState state)
{
    return state == dcp::v1::JOB_STATE_SUCCEEDED || state == dcp::v1::JOB_STATE_FAILED;
}

void* JobManager::SweepRoutine(void* argument)
{
    auto* manager = static_cast<JobManager*>(argument);
    while (manager->m_running.load(std::memory_order_acquire)) {
        manager->SweepUnavailableWorkers();
        std::unique_lock<bthread::Mutex> waitLock(manager->m_waitMutex);
        if (!manager->m_running.load(std::memory_order_acquire)) {
            break;
        }
        manager->m_waitCondition.wait_for(waitLock, static_cast<int64_t>(manager->m_sweepInterval.count()) * 1000);
    }
    return nullptr;
}

}  // namespace dcp
