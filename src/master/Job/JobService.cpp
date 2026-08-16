/**
 * @file JobService.cpp
 * @brief Master 同步与异步 Job 执行编排实现
 */

#include "JobService.h"

#include <algorithm>
#include <cstddef>
#include <exception>
#include <limits>
#include <stdexcept>
#include <utility>

#include <nlohmann/json.hpp>

#include "Identity/Uuid.h"
#include "Log/Log.h"
#include "Protocol/ProtocolValidation.h"

namespace dcp {
namespace {

constexpr auto kMaximumSweepInterval = std::chrono::milliseconds(std::numeric_limits<std::int64_t>::max() / 1000);
constexpr std::size_t kMaximumJobIdGenerationAttempts = 3;

}  // namespace

JobService::JobService(JobRegistry& jobRegistry, WorkerService& workerService, JobExecutionPort executionPort,
                       JobServiceOptions options, JobIdGenerator jobIdGenerator)
    : m_jobRegistry(jobRegistry),
      m_workerService(workerService),
      m_executionPort(std::move(executionPort)),
      m_options(options),
      m_jobIdGenerator(jobIdGenerator ? std::move(jobIdGenerator) : JobIdGenerator([]() { return GenerateUuidV4(); })),
      m_executor(m_options.executor)
{
    if (!m_executionPort.calculate) {
        throw std::invalid_argument("JobExecutionPort 的 calculate 回调不得为空");
    }
    if (m_options.executor.workerThreads == 0 || m_options.executor.queueCapacity == 0) {
        throw std::invalid_argument("JobExecutor 线程数和队列容量必须大于 0");
    }
    m_options.sweepInterval = std::clamp(m_options.sweepInterval, std::chrono::milliseconds(1), kMaximumSweepInterval);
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
    if (!m_accepting.load(std::memory_order_acquire)) {
        return {JobEventCode::kUnavailable, "服务尚未启动或正在停止，不接受新任务", ""};
    }

    for (std::size_t attempt = 0; attempt < kMaximumJobIdGenerationAttempts; ++attempt) {
        const std::string jobId = m_jobIdGenerator();
        if (!m_jobRegistry.CreatePendingJob(jobId, routeKey)) {
            continue;
        }

        const bool submitted = m_executor.TrySubmit(
            [this, jobId, routeKey, payloadJson]() { ExecuteAsync(jobId, routeKey, payloadJson); },
            [this, jobId]() { m_jobRegistry.ApplyDispatchFailureIfPending(jobId, "Master 正在停止，任务未开始执行"); });
        if (!submitted) {
            m_jobRegistry.RemovePendingJob(jobId);
            return {JobEventCode::kUnavailable, "异步任务队列已满或正在停止，请稍后重试", ""};
        }
        return {JobEventCode::kOk, "任务已接受", jobId};
    }
    return {JobEventCode::kInternalError, "无法创建 Job 记录", ""};
}

CalculateResult JobService::Calculate(const std::string& routeKey, const std::string& payloadJson)
{
    return Run(routeKey, payloadJson);
}

CalculateResult JobService::Run(const std::string& routeKey, const std::string& payloadJson)
{
    const nlohmann::json payload = nlohmann::json::parse(payloadJson, nullptr, false);
    if (!IsValidRouteKey(routeKey) || payload.is_discarded() || !payload.is_object()) {
        return {WorkerCallStatus::kInvalidArgument, "", "route_key 或 JSON payload 无效"};
    }

    WorkerReservationResult reservationResult = m_workerService.ReserveWorker(routeKey);
    if (!reservationResult.reservation.has_value()) {
        const WorkerCallStatus status = reservationResult.status == WorkerRouteSelectionStatus::kNotFound
                                            ? WorkerCallStatus::kNotFound
                                            : WorkerCallStatus::kUnavailable;
        const std::string message = reservationResult.status == WorkerRouteSelectionStatus::kNotFound
                                        ? "route_key 没有可用 Worker"
                                        : "支持 route_key 的 Worker 均已满载";
        return {status, "", message};
    }

    const WorkerDispatchTarget target = reservationResult.reservation->Target();
    CalculateResult result = CallCalculateNoThrow(target, CalculateCommand{routeKey, payloadJson});
    if (result.status == WorkerCallStatus::kTransportFailure) {
        m_workerService.InvalidateSession(target, "Worker v2 Calculate 传输失败");
    }
    return result;
}

std::optional<MasterJobRecord> JobService::GetJob(const std::string& jobId)
{
    return m_jobRegistry.FindJob(jobId);
}

std::size_t JobService::JobCount() const
{
    return m_jobRegistry.JobCount();
}

JobEventApplyResult JobService::ApplyEvent(const WorkerJobEvent& event)
{
    const WorkerDispatchTarget target{event.endpoint, event.workerInstanceId};
    return m_jobRegistry.ApplyWorkerEvent(event,
                                          m_workerService.IsWorkerAvailable(target.endpoint, target.workerInstanceId));
}

void JobService::FailJobsForWorker(const std::string& endpoint, const std::string& workerInstanceId,
                                   const std::string& errorMessage)
{
    m_jobRegistry.FailJobsForWorker(endpoint, workerInstanceId, errorMessage);
}

bool JobService::Start()
{
    {
        std::unique_lock<bthread::Mutex> lock(m_lifecycleMutex);
        while (m_lifecycleState == LifecycleState::kStarting || m_lifecycleState == LifecycleState::kStopping) {
            m_lifecycleCondition.wait(lock);
        }
        if (m_lifecycleState == LifecycleState::kRunning) {
            return true;
        }
        m_lifecycleState = LifecycleState::kStarting;
    }

    if (!m_executor.Start()) {
        std::lock_guard<bthread::Mutex> lock(m_lifecycleMutex);
        m_lifecycleState = LifecycleState::kStopped;
        m_lifecycleCondition.notify_all();
        return false;
    }
    m_running.store(true, std::memory_order_release);
    if (bthread_start_background(&m_sweepBthread, nullptr, &JobService::SweepRoutine, this) != 0) {
        m_running.store(false, std::memory_order_release);
        m_executor.Stop();
        std::lock_guard<bthread::Mutex> lock(m_lifecycleMutex);
        m_lifecycleState = LifecycleState::kStopped;
        m_lifecycleCondition.notify_all();
        return false;
    }

    m_accepting.store(true, std::memory_order_release);
    {
        std::lock_guard<bthread::Mutex> lock(m_lifecycleMutex);
        m_lifecycleState = LifecycleState::kRunning;
        m_lifecycleCondition.notify_all();
    }
    return true;
}

void JobService::Stop()
{
    {
        std::unique_lock<bthread::Mutex> lock(m_lifecycleMutex);
        while (m_lifecycleState == LifecycleState::kStarting || m_lifecycleState == LifecycleState::kStopping) {
            m_lifecycleCondition.wait(lock);
        }
        if (m_lifecycleState == LifecycleState::kStopped) {
            m_accepting.store(false, std::memory_order_release);
            return;
        }
        m_lifecycleState = LifecycleState::kStopping;
    }

    m_accepting.store(false, std::memory_order_release);
    m_executor.Stop();
    m_running.store(false, std::memory_order_release);
    m_waitCondition.notify_all();
    bthread_join(m_sweepBthread, nullptr);

    {
        std::lock_guard<bthread::Mutex> lock(m_lifecycleMutex);
        m_lifecycleState = LifecycleState::kStopped;
        m_lifecycleCondition.notify_all();
    }
}

void JobService::ExecuteAsync(const std::string& jobId, const std::string& routeKey, const std::string& payloadJson)
{
    if (!m_jobRegistry.MarkRunning(jobId)) {
        return;
    }
    const CalculateResult result = Run(routeKey, payloadJson);
    m_jobRegistry.CompleteJob(jobId, result.status == WorkerCallStatus::kOk, result.resultJson, result.message);
}

CalculateResult JobService::CallCalculateNoThrow(const WorkerDispatchTarget& target,
                                                 const CalculateCommand& command) const
{
    try {
        return m_executionPort.calculate(target, command);
    } catch (const std::exception& error) {
        const std::string message = std::string("调用 Worker Calculate 异常: ") + error.what();
        WARNLOG("%s", message.c_str());
        return {WorkerCallStatus::kInternal, "", message};
    } catch (...) {
        const std::string message = "调用 Worker Calculate 发生未知异常";
        WARNLOG("%s", message.c_str());
        return {WorkerCallStatus::kInternal, "", message};
    }
}

void JobService::SweepJobs()
{
    m_jobRegistry.CleanupTerminalJobs();
}

void* JobService::SweepRoutine(void* argument)
{
    auto* service = static_cast<JobService*>(argument);
    while (service->m_running.load(std::memory_order_acquire)) {
        service->SweepJobs();
        std::unique_lock<bthread::Mutex> lock(service->m_waitMutex);
        if (!service->m_running.load(std::memory_order_acquire)) {
            break;
        }
        service->m_waitCondition.wait_for(lock, static_cast<int64_t>(service->m_options.sweepInterval.count()) * 1000);
    }
    return nullptr;
}

}  // namespace dcp
