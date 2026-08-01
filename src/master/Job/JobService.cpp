/**
 * @file JobService.cpp
 * @brief Master Job 生命周期编排实现
 */

#include "JobService.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <mutex>
#include <utility>

#include <nlohmann/json.hpp>
#include <google/protobuf/util/json_util.h>

#include "Identity/Uuid.h"
#include "Protocol/ProtocolValidation.h"

namespace dcp {
namespace {

constexpr auto kMaximumSweepInterval = std::chrono::milliseconds(std::numeric_limits<std::int64_t>::max() / 1000);
constexpr std::size_t kMaximumJobIdGenerationAttempts = 3;

/** @brief 将 Proto JobState 转换为内部 JobState */
JobState ProtoJobStateToInternal(dcp::v1::JobState state)
{
    switch (state) {
        case dcp::v1::JOB_STATE_PENDING:
            return JobState::kPending;
        case dcp::v1::JOB_STATE_RUNNING:
            return JobState::kRunning;
        case dcp::v1::JOB_STATE_SUCCEEDED:
            return JobState::kSucceeded;
        case dcp::v1::JOB_STATE_FAILED:
            return JobState::kFailed;
        default:
            return JobState::kPending;
    }
}

}  // namespace

JobService::JobService(JobRegistry& jobRegistry, WorkerService& workerService, WorkerTaskClient& taskClient,
                       std::chrono::milliseconds sweepInterval, std::chrono::milliseconds refreshStaleThreshold,
                       JobIdGenerator jobIdGenerator)
    : m_jobRegistry(jobRegistry),
      m_workerService(workerService),
      m_taskClient(taskClient),
      m_sweepInterval(std::clamp(sweepInterval, std::chrono::milliseconds(1), kMaximumSweepInterval)),
      m_refreshStaleThreshold(std::max(std::chrono::milliseconds(0), refreshStaleThreshold)),
      m_jobIdGenerator(jobIdGenerator ? std::move(jobIdGenerator) : JobIdGenerator([]() { return GenerateUuidV4(); }))
{
}

JobService::~JobService()
{
    Stop();
}

RouteJobStartResult JobService::StartJob(const std::string& routeKey, const std::string& payloadJson)
{
    const nlohmann::json payload = nlohmann::json::parse(payloadJson, nullptr, false);
    if (!IsValidRouteKey(routeKey) || payload.is_discarded() || !payload.is_object()) {
        return {JobEventCode::kInvalidArgument, "route_key 或 JSON payload 无效", ""};
    }

    const WorkerRouteSelectionResult selection = m_workerService.SelectWorker(routeKey);
    if (!selection.target.has_value()) {
        const bool routeNotFound = selection.status == WorkerRouteSelectionStatus::kNotFound;
        const JobEventCode errorCode = routeNotFound ? JobEventCode::kNotFound : JobEventCode::kUnavailable;
        const std::string errorMessage =
            routeNotFound ? "route_key 没有可用 Worker" : "支持 route_key 的 Worker 均已满载";
        const std::optional<std::string> jobId = CreateFailedJob(routeKey, errorMessage);
        if (!jobId.has_value()) {
            return {JobEventCode::kInternalError, "无法创建 Job 记录", ""};
        }
        return {errorCode, errorMessage, *jobId};
    }

    const std::optional<std::string> jobId = CreatePendingJob(*selection.target, routeKey);
    if (!jobId.has_value()) {
        return {JobEventCode::kInternalError, "无法创建 Job 记录", ""};
    }

    const RouteJobDispatchResult dispatchResult =
        m_taskClient.StartTask(StartTaskCommand{*selection.target, *jobId, routeKey, payloadJson});
    if (dispatchResult.code != dcp::v1::OPERATION_CODE_OK) {
        InvalidateOnInstanceMismatch(dispatchResult.failureReason, *selection.target);
        m_jobRegistry.ApplyDispatchFailure(*jobId, dispatchResult.message);
        const JobEventCode mappedCode =
            dispatchResult.code == dcp::v1::OPERATION_CODE_NOT_FOUND ? JobEventCode::kNotFound
            : dispatchResult.code == dcp::v1::OPERATION_CODE_UNAVAILABLE ? JobEventCode::kUnavailable
            : dispatchResult.code == dcp::v1::OPERATION_CODE_INVALID_ARGUMENT ? JobEventCode::kInvalidArgument
            : JobEventCode::kInternalError;
        return {mappedCode, dispatchResult.message, *jobId};
    }
    return {JobEventCode::kOk, "任务已接受", *jobId};
}

std::optional<std::string> JobService::CreatePendingJob(const WorkerDispatchTarget& target, const std::string& routeKey)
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

std::optional<std::string> JobService::CreateFailedJob(const std::string& routeKey, const std::string& errorMessage)
{
    for (std::size_t attempt = 0; attempt < kMaximumJobIdGenerationAttempts; ++attempt) {
        const std::string jobId = m_jobIdGenerator();
        if (m_jobRegistry.CreateFailedJob(jobId, routeKey, errorMessage)) {
            return jobId;
        }
    }
    return std::nullopt;
}

std::optional<MasterJobRecord> JobService::GetJob(const std::string& jobId)
{
    const auto current = m_jobRegistry.FindJob(jobId);
    if (!current.has_value() || IsTerminal(current->state) || current->workerEndpoint.empty() ||
        (std::chrono::steady_clock::now() - current->updatedAt) < m_refreshStaleThreshold) {
        return current;
    }

    const WorkerDispatchTarget target{current->workerEndpoint, current->workerInstanceId};
    if (!m_workerService.IsWorkerAvailable(target.endpoint, target.workerInstanceId)) {
        m_jobRegistry.FailJobsForWorker(target.endpoint, target.workerInstanceId, "绑定 Worker 已失效或快照过期");
        return m_jobRegistry.FindJob(jobId);
    }

    const RefreshTaskResult refreshResult = m_taskClient.GetTask(GetTaskCommand{target, jobId});
    InvalidateOnInstanceMismatch(refreshResult.failureReason, target);
    if (refreshResult.code == dcp::v1::OPERATION_CODE_UNAVAILABLE) {
        const std::string errorMessage =
            refreshResult.message.empty() ? "绑定 Worker 实例已变更" : refreshResult.message;
        m_jobRegistry.FailJobsForWorker(target.endpoint, target.workerInstanceId, errorMessage);
        return m_jobRegistry.FindJob(jobId);
    }
    if (refreshResult.fetched) {
        // 将 Proto 结果转换为 JSON 字符串
        std::string resultJson;
        if (refreshResult.result.fields().size() > 0) {
            google::protobuf::util::JsonPrintOptions jsonOptions;
            jsonOptions.preserve_proto_field_names = true;
            google::protobuf::util::MessageToJsonString(refreshResult.result, &resultJson, jsonOptions);
        }
        JobRefreshData refreshData;
        refreshData.fetched = true;
        refreshData.state = ProtoJobStateToInternal(refreshResult.state);
        refreshData.progressPercent = refreshResult.progressPercent;
        refreshData.resultJson = resultJson;
        refreshData.errorMessage = refreshResult.errorMessage;
        m_jobRegistry.ApplyWorkerRefresh(jobId, target, refreshData);
    }
    return m_jobRegistry.FindJob(jobId);
}

std::size_t JobService::JobCount() const
{
    return m_jobRegistry.JobCount();
}

JobEventApplyResult JobService::ApplyEvent(const WorkerJobEvent& event)
{
    const WorkerDispatchTarget target{event.endpoint, event.workerInstanceId};
    return m_jobRegistry.ApplyWorkerEvent(event, m_workerService.IsWorkerAvailable(target.endpoint,
                                                                                   target.workerInstanceId));
}

void JobService::FailJobsForWorker(const std::string& endpoint, const std::string& workerInstanceId,
                                   const std::string& errorMessage)
{
    m_jobRegistry.FailJobsForWorker(endpoint, workerInstanceId, errorMessage);
}

void JobService::SweepUnavailableWorkers()
{
    m_workerService.ExpireSessions();
    m_jobRegistry.CleanupTerminalJobs();
}

bool JobService::Start()
{
    std::lock_guard<bthread::Mutex> lifecycleLock(m_lifecycleMutex);
    if (m_sweepStarted) {
        return true;
    }
    m_running.store(true, std::memory_order_release);
    if (bthread_start_background(&m_sweepBthread, nullptr, &JobService::SweepRoutine, this) != 0) {
        m_running.store(false, std::memory_order_release);
        return false;
    }
    m_sweepStarted = true;
    return true;
}

void JobService::Stop()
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

void JobService::InvalidateOnInstanceMismatch(WorkerCallFailureReason failureReason,
                                              const WorkerDispatchTarget& target)
{
    if (failureReason == WorkerCallFailureReason::kInstanceMismatch) {
        m_workerService.InvalidateSession(target, "Worker 实例已变更");
    }
}

bool JobService::IsTerminal(JobState state)
{
    return state == JobState::kSucceeded || state == JobState::kFailed;
}

void* JobService::SweepRoutine(void* argument)
{
    auto* service = static_cast<JobService*>(argument);
    while (service->m_running.load(std::memory_order_acquire)) {
        service->SweepUnavailableWorkers();
        std::unique_lock<bthread::Mutex> waitLock(service->m_waitMutex);
        if (!service->m_running.load(std::memory_order_acquire)) {
            break;
        }
        service->m_waitCondition.wait_for(waitLock, static_cast<int64_t>(service->m_sweepInterval.count()) * 1000);
    }
    return nullptr;
}

}  // namespace dcp
