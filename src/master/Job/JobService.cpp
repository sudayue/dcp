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

using execution_contract::ExecutionCode;
using execution_contract::ExecutionCommand;
using execution_contract::ExecutionOutcome;
using execution_contract::RouteKey;

constexpr auto kMaximumSweepInterval = std::chrono::milliseconds(std::numeric_limits<std::int64_t>::max() / 1000);
constexpr std::size_t kMaximumJobIdGenerationAttempts = 3;

/** @brief 在途槽位 RAII 守卫：Calculate 返回（含异常路径之外的正常返回）后释放 */
class InflightGuard
{
public:
    explicit InflightGuard(std::atomic<std::size_t>& counter) : m_counter(counter) {}

    InflightGuard(const InflightGuard&) = delete;
    InflightGuard& operator=(const InflightGuard&) = delete;

    ~InflightGuard() { m_counter.fetch_sub(1, std::memory_order_release); }

private:
    std::atomic<std::size_t>& m_counter;
};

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
    if (m_options.executor.queueMaxPayloadBytes == 0) {
        throw std::invalid_argument("JobExecutor 排队字节预算必须大于 0");
    }
    if (m_options.maxInflightCalculations == 0) {
        throw std::invalid_argument("同步计算在途上限必须大于 0");
    }
    if (m_options.maxPayloadBytes == 0) {
        throw std::invalid_argument("单次输入字节上限必须大于 0");
    }
    m_options.sweepInterval = std::clamp(m_options.sweepInterval, std::chrono::milliseconds(1), kMaximumSweepInterval);
}

JobService::~JobService()
{
    Stop();
}

RouteJobStartResult JobService::StartJob(const std::string& routeKey, const std::string& payloadJson)
{
    // 廉价长度拒绝先于 DOM 解析：超大输入不应付出解析成本，也不应占用排队字节预算
    if (payloadJson.size() > m_options.maxPayloadBytes) {
        return {JobStartCode::kInvalidArgument, "JSON payload 超过大小上限", ""};
    }
    const nlohmann::json payload = nlohmann::json::parse(payloadJson, nullptr, false);
    if (!IsValidRouteKey(routeKey) || payload.is_discarded() || !payload.is_object()) {
        return {JobStartCode::kInvalidArgument, "route_key 或 JSON payload 无效", ""};
    }
    if (!m_accepting.load(std::memory_order_acquire)) {
        return {JobStartCode::kUnavailable, "服务尚未启动或正在停止，不接受新任务", ""};
    }

    for (std::size_t attempt = 0; attempt < kMaximumJobIdGenerationAttempts; ++attempt) {
        const std::string jobId = m_jobIdGenerator();
        if (!m_jobRegistry.CreatePendingJob(jobId, routeKey)) {
            continue;
        }

        const bool submitted = m_executor.TrySubmit(
            [this, jobId, routeKey, payloadJson]() { ExecuteAsync(jobId, routeKey, payloadJson); },
            [this, jobId]() { m_jobRegistry.FailPendingJob(jobId, "Master 正在停止，任务未开始执行"); },
            payloadJson.size());
        if (!submitted) {
            m_jobRegistry.RemovePendingJob(jobId);
            return {JobStartCode::kUnavailable, "异步任务队列已满或正在停止，请稍后重试", ""};
        }
        return {JobStartCode::kOk, "任务已接受", jobId};
    }
    return {JobStartCode::kInternalError, "无法创建 Job 记录", ""};
}

ExecutionOutcome JobService::Calculate(const ExecutionCommand& command)
{
    // 在途闸门：非阻塞 CAS 获取，超限快速拒绝，避免慢 Worker 计算占满北向 HTTP 线程池
    std::size_t current = m_inflightCalculations.load(std::memory_order_relaxed);
    while (current < m_options.maxInflightCalculations) {
        if (m_inflightCalculations.compare_exchange_weak(current, current + 1, std::memory_order_acquire,
                                                         std::memory_order_relaxed)) {
            const InflightGuard guard(m_inflightCalculations);
            return Run(command);
        }
    }
    return ExecutionOutcome::Failed(ExecutionCode::kUnavailable, "同步计算在途数量已达上限，请稍后重试");
}

ExecutionOutcome JobService::Run(const ExecutionCommand& command)
{
    // 同步入口同样先做廉价长度拒绝：JobService 是可复用服务，不得依赖北向 HTTP
    // 已经做过 payload 上限校验
    if (command.payloadJson.size() > m_options.maxPayloadBytes) {
        return ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "JSON payload 超过大小上限");
    }
    const nlohmann::json payload = nlohmann::json::parse(command.payloadJson, nullptr, false);
    if (payload.is_discarded() || !payload.is_object()) {
        return ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "JSON payload 无效");
    }

    const ReserveResult reservationResult = m_workerService.ReserveWorker(command.target);
    if (std::holds_alternative<ReserveFailure>(reservationResult)) {
        const bool notFound = std::get<ReserveFailure>(reservationResult) == ReserveFailure::kNotFound;
        return ExecutionOutcome::Failed(notFound ? ExecutionCode::kNotFound : ExecutionCode::kUnavailable,
                                        notFound ? "route_key 没有可用 Worker" : "支持 route_key 的 Worker 均已满载");
    }

    const WorkerDispatchTarget target = std::get<WorkerReservation>(reservationResult).Target();
    ExecutionOutcome result = CallCalculateNoThrow(target, command);
    if (result.Code() == ExecutionCode::kTransportFailure || result.Code() == ExecutionCode::kInstanceMismatch) {
        m_workerService.InvalidateSession(target);
    } else if (result.Code() == ExecutionCode::kTimeout) {
        WARNLOG("Worker 计算超时但保留会话: route_key=%s endpoint=%s", command.target.Value().c_str(),
                target.endpoint.c_str());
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
    // 谓词修改与 notify 同持 m_waitMutex，遵循标准唤醒纪律（避免丢失唤醒窗口）
    {
        std::lock_guard<bthread::Mutex> lock(m_waitMutex);
        m_running.store(false, std::memory_order_release);
        m_waitCondition.notify_all();
    }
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
    const auto parsedRouteKey = RouteKey::Parse(routeKey);
    const ExecutionOutcome result = parsedRouteKey.has_value()
                                        ? Run({*parsedRouteKey, payloadJson})
                                        : ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "route_key 无效");
    m_jobRegistry.CompleteJob(jobId, result);
}

ExecutionOutcome JobService::CallCalculateNoThrow(const WorkerDispatchTarget& target,
                                                  const ExecutionCommand& command) const
{
    try {
        return m_executionPort.calculate(target, command);
    } catch (const std::exception& error) {
        const std::string message = std::string("调用 Worker Calculate 异常: ") + error.what();
        WARNLOG("%s", message.c_str());
        return ExecutionOutcome::Failed(ExecutionCode::kInternal, message);
    } catch (...) {
        const std::string message = "调用 Worker Calculate 发生未知异常";
        WARNLOG("%s", message.c_str());
        return ExecutionOutcome::Failed(ExecutionCode::kInternal, message);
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
