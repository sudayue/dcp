#include "JobService.h"

#include <algorithm>
#include <chrono>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <utility>

#include <nlohmann/json.hpp>

#include "Identity/Uuid.h"
#include "Log/Log.h"
#include "Protocol/ProtocolValidation.h"

namespace dcp {
using execution_contract::ExecutionCode;
using execution_contract::ExecutionCommand;
using execution_contract::ExecutionDone;
using execution_contract::ExecutionOutcome;
using execution_contract::RouteKey;

struct JobService::Calculation
{
    ~Calculation()
    {
        done = {};
        if (owner) {
            owner->ReleaseCalculation();
        }
    }
    void Complete(ExecutionOutcome result)
    {
        auto completion = std::move(done);
        try {
            completion(std::move(result));
        } catch (...) {
            ERRLOG("直接计算完成通知异常");
        }
    }
    JobService* owner = nullptr;
    ExecutionDone done;
};

JobService::JobService(JobRegistry& jobRegistry, WorkerService& workerService, JobExecutionPort executionPort,
                       JobServiceOptions options, JobIdGenerator jobIdGenerator)
    : m_jobRegistry(jobRegistry),
      m_workerService(workerService),
      m_executionPort(std::move(executionPort)),
      m_options(options),
      m_jobIdGenerator(jobIdGenerator ? std::move(jobIdGenerator) : JobIdGenerator([] { return GenerateUuidV4(); })),
      m_executor(m_options.executor)
{
    if (!m_executionPort.calculate || options.executor.maxInflight == 0 || options.executor.queueCapacity == 0 ||
        options.executor.queueMaxPayloadBytes == 0 || options.maxInflightCalculations == 0 ||
        options.maxPayloadBytes == 0) {
        throw std::invalid_argument("计算端口不得为空，执行容量与字节预算必须大于 0");
    }
    m_options.sweepInterval = std::clamp(options.sweepInterval, std::chrono::milliseconds(1),
                                         std::chrono::milliseconds(std::numeric_limits<std::int64_t>::max() / 1000));
}
JobService::~JobService()
{
    Stop();
}

RouteJobStartResult JobService::StartJob(const std::string& routeKey, const std::string& payloadJson)
{
    if (payloadJson.size() > m_options.maxPayloadBytes) {
        return {JobStartCode::kInvalidArgument, "JSON payload 超过大小上限", ""};
    }
    const auto payload = nlohmann::json::parse(payloadJson, nullptr, false);
    const auto route = RouteKey::Parse(routeKey);
    if (!route || payload.is_discarded() || !payload.is_object()) {
        return {JobStartCode::kInvalidArgument, "route_key 或 JSON payload 无效", ""};
    }
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        if (m_state != State::kRunning) {
            return {JobStartCode::kUnavailable, "服务尚未启动或正在停止，不接受新任务", ""};
        }
    }
    constexpr std::size_t MAX_ATTEMPTS = 3;
    for (std::size_t attempt = 0; attempt < MAX_ATTEMPTS; ++attempt) {
        const auto jobId = m_jobIdGenerator();
        if (!m_jobRegistry.CreatePendingJob(jobId, routeKey)) {
            continue;
        }
        bool submitted = false;
        try {
            submitted = m_executor.TrySubmit(
                [this, jobId, command = ExecutionCommand{*route, payloadJson}](ExecutionDone done) mutable {
                    m_jobRegistry.MarkRunning(jobId);
                    Dispatch(std::move(command), std::move(done));
                },
                [this, jobId](ExecutionOutcome result) { m_jobRegistry.CompleteJob(jobId, result); },
                [this, jobId] { m_jobRegistry.FailPendingJob(jobId, "Master 正在停止，任务未开始执行"); },
                payloadJson.size());
        } catch (...) {
            m_jobRegistry.RemovePendingJob(jobId);
            return {JobStartCode::kInternalError, "无法建立 Job 派发状态", ""};
        }
        if (!submitted) {
            m_jobRegistry.RemovePendingJob(jobId);
            return {JobStartCode::kUnavailable, "异步任务队列已满或正在停止，请稍后重试", ""};
        }
        return {JobStartCode::kOk, "任务已接受", jobId};
    }
    return {JobStartCode::kInternalError, "无法创建 Job 记录", ""};
}

void JobService::CalculateAsync(ExecutionCommand command, ExecutionDone done)
{
    if (!done) {
        throw std::invalid_argument("计算完成函数不得为空");
    }
    auto call = std::make_shared<Calculation>();
    call->done = std::move(done);
    const char* rejection = nullptr;
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        if (m_state != State::kRunning) {
            rejection = "服务尚未启动或正在停止，不接受新任务";
        } else if (m_inflightCalculations >= m_options.maxInflightCalculations) {
            rejection = "同步计算在途数量已达上限，请稍后重试";
        } else {
            call->owner = this;
            ++m_inflightCalculations;
        }
    }
    if (rejection) {
        call->Complete(ExecutionOutcome::Failed(ExecutionCode::kUnavailable, rejection));
        return;
    }
    try {
        if (command.payloadJson.size() > m_options.maxPayloadBytes) {
            call->Complete(ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "JSON payload 超过大小上限"));
            return;
        }
        const auto payload = nlohmann::json::parse(command.payloadJson, nullptr, false);
        if (payload.is_discarded() || !payload.is_object()) {
            call->Complete(ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "JSON payload 无效"));
            return;
        }
        Dispatch(std::move(command), [call](ExecutionOutcome result) { call->Complete(std::move(result)); });
    } catch (...) {
        call->Complete(ExecutionOutcome::Failed(ExecutionCode::kInternal, "无法发起计算"));
    }
}

void JobService::Dispatch(ExecutionCommand command, ExecutionDone done)
{
    struct DispatchCall
    {
        DispatchCall(ExecutionDone completion, WorkerReservation reserved, WorkerService& service)
            : done(std::move(completion)),
              reservation(std::move(reserved)),
              workers(service),
              target(reservation.Target())
        {
        }
        void Complete(ExecutionOutcome result)
        {
            try {
                if (result.Code() == ExecutionCode::kTransportFailure ||
                    result.Code() == ExecutionCode::kInstanceMismatch) {
                    workers.InvalidateSession(target);
                } else if (result.Code() == ExecutionCode::kTimeout) {
                    WARNLOG("Worker 计算超时但保留会话: endpoint=%s", target.endpoint.c_str());
                }
            } catch (...) {
                result = ExecutionOutcome::Failed(ExecutionCode::kInternal, "处理 Worker 结果异常");
            }
            try {
                done(std::move(result));
            } catch (...) {
                ERRLOG("Worker 结果处理异常");
            }
        }
        // 成员逆序销毁：先归还 Worker 容量，再释放上层在途凭证。
        ExecutionDone done;
        WorkerReservation reservation;
        WorkerService& workers;
        WorkerDispatchTarget target;
    };
    std::shared_ptr<DispatchCall> call;
    try {
        auto result = m_workerService.ReserveWorker(command.target);
        if (std::holds_alternative<ReserveFailure>(result)) {
            const bool notFound = std::get<ReserveFailure>(result) == ReserveFailure::kNotFound;
            done(
                ExecutionOutcome::Failed(notFound ? ExecutionCode::kNotFound : ExecutionCode::kUnavailable,
                                         notFound ? "route_key 没有可用 Worker" : "支持 route_key 的 Worker 均已满载"));
            return;
        }
        call = std::make_shared<DispatchCall>(done, std::move(std::get<WorkerReservation>(result)), m_workerService);
        m_executionPort.calculate(call->target, std::move(command),
                                  [call](ExecutionOutcome outcome) { call->Complete(std::move(outcome)); });
    } catch (const std::exception& error) {
        auto failure = ExecutionOutcome::Failed(ExecutionCode::kInternal,
                                                "调用 Worker Calculate 异常: " + std::string(error.what()));
        if (call) {
            call->Complete(std::move(failure));
        } else {
            done(std::move(failure));
        }
    } catch (...) {
        auto failure = ExecutionOutcome::Failed(ExecutionCode::kInternal, "调用 Worker Calculate 发生未知异常");
        if (call) {
            call->Complete(std::move(failure));
        } else {
            done(std::move(failure));
        }
    }
}

std::optional<MasterJobRecord> JobService::GetJob(const std::string& jobId)
{
    return m_jobRegistry.FindJob(jobId);
}
std::size_t JobService::JobCount() const
{
    return m_jobRegistry.JobCount();
}
std::size_t JobService::InflightCalculationCount() const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_inflightCalculations;
}
void JobService::ReleaseCalculation()
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    --m_inflightCalculations;
    m_condition.notify_all();
}
bool JobService::Start()
{
    std::unique_lock<bthread::Mutex> lock(m_mutex);
    while (m_state == State::kStarting || m_state == State::kClosing || m_state == State::kDraining) {
        m_condition.wait(lock);
    }
    if (m_state == State::kRunning) {
        return true;
    }
    if (m_state != State::kStopped) {
        return false;
    }
    m_state = State::kStarting;
    lock.unlock();
    bool started = m_executor.Start();
    if (started) {
        started = bthread_start_background(&m_sweepBthread, nullptr, &JobService::SweepRoutine, this) == 0;
    }
    if (!started) {
        m_executor.Stop();
    }
    lock.lock();
    m_state = started ? State::kRunning : State::kStopped;
    m_condition.notify_all();
    return started;
}
void JobService::Close()
{
    std::unique_lock<bthread::Mutex> lock(m_mutex);
    while (m_state == State::kStarting || m_state == State::kClosing) {
        m_condition.wait(lock);
    }
    if (m_state != State::kRunning) {
        return;
    }
    m_state = State::kClosing;
    m_condition.notify_all();
    lock.unlock();
    m_executor.Close();
    lock.lock();
    m_state = State::kClosed;
    m_condition.notify_all();
}
void JobService::Stop()
{
    Close();
    std::unique_lock<bthread::Mutex> lock(m_mutex);
    while (m_state != State::kClosed) {
        if (m_state == State::kStopped) {
            return;
        }
        if (m_state == State::kRunning) {
            lock.unlock();
            Close();
            lock.lock();
        } else {
            m_condition.wait(lock);
        }
    }
    m_state = State::kDraining;
    lock.unlock();
    m_executor.Stop();
    lock.lock();
    const auto deadline = std::chrono::steady_clock::now() + m_options.stopDrainTimeout;
    bool diagnosed = false;
    while (m_inflightCalculations != 0) {
        const auto remaining =
            std::chrono::duration_cast<std::chrono::microseconds>(deadline - std::chrono::steady_clock::now()).count();
        if (!diagnosed && remaining <= 0) {
            WARNLOG("JobService 停止排空超过诊断阈值，继续等待 %zu 个计算", m_inflightCalculations);
            diagnosed = true;
        }
        if (diagnosed) {
            m_condition.wait(lock);
        } else {
            m_condition.wait_for(lock, remaining);
        }
    }
    lock.unlock();
    bthread_join(m_sweepBthread, nullptr);
    lock.lock();
    m_state = State::kStopped;
    m_condition.notify_all();
}
void* JobService::SweepRoutine(void* argument)
{
    auto* service = static_cast<JobService*>(argument);
    std::unique_lock<bthread::Mutex> lock(service->m_mutex);
    while (service->m_state == State::kStarting) {
        service->m_condition.wait(lock);
    }
    while (service->m_state == State::kRunning) {
        lock.unlock();
        service->m_jobRegistry.CleanupTerminalJobs();
        lock.lock();
        if (service->m_state == State::kRunning) {
            service->m_condition.wait_for(lock, service->m_options.sweepInterval.count() * 1000);
        }
    }
    return nullptr;
}
}  // namespace dcp
