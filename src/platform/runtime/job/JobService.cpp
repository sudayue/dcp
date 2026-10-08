#include "JobService.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <exception>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <type_traits>
#include <utility>

#include "Identity/Uuid.h"
#include "Log/Log.h"

namespace dcp {
using execution_contract::ExecutionCode;
using execution_contract::ExecutionDone;
using execution_contract::ExecutionInvocation;
using execution_contract::ExecutionOutcome;

class JobService::ResultWriter
{
public:
    explicit ResultWriter(std::size_t maxPending)
        : m_maxPending(maxPending)
    {
    }
    ~ResultWriter() { Stop(); }
    bool Start()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_accepting) {
            return true;
        }
        m_accepting = true;
        try {
            m_thread = std::thread([this] { Run(); });
        } catch (...) {
            m_accepting = false;
            return false;
        }
        return true;
    }
    void Submit(ExecutionOutcome outcome, ExecutionDone done)
    {
        Delivery delivery{std::move(outcome), std::move(done)};
        if (!delivery.outcome.IsSucceeded()) {
            Deliver(std::move(delivery));
            return;
        }
        try {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (m_accepting && m_queue.size() < m_maxPending) {
                // Delivery 的移动不抛异常；分配失败时完成权仍在当前栈上。
                m_queue.push_back(std::move(delivery));
                m_condition.notify_one();
                return;
            }
        } catch (...) {
            ERRLOG("无法调度有界结果写入");
        }
        delivery.outcome = ExecutionOutcome::Failed(ExecutionCode::kInternal, "无法调度结果写入，Job 失败");
        Deliver(std::move(delivery));
    }
    void Stop()
    {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_accepting = false;
            m_condition.notify_all();
        }
        if (m_thread.joinable()) {
            m_thread.join();
        }
    }

private:
    struct Delivery
    {
        ExecutionOutcome outcome;
        ExecutionDone done;
    };
    static_assert(std::is_nothrow_move_constructible_v<Delivery>);
    static void Deliver(Delivery delivery) noexcept
    {
        try {
            delivery.done(std::move(delivery.outcome));
        } catch (...) {
            ERRLOG("Job 结果写入完成通知异常，完成权已交付");
        }
    }
    void Run()
    {
        while (true) {
            std::optional<Delivery> delivery;
            {
                std::unique_lock<std::mutex> lock(m_mutex);
                m_condition.wait(lock, [this] { return !m_accepting || !m_queue.empty(); });
                if (m_queue.empty()) {
                    return;
                }
                delivery.emplace(std::move(m_queue.front()));
                m_queue.pop_front();
            }
            Deliver(std::move(*delivery));
        }
    }
    const std::size_t m_maxPending;
    std::mutex m_mutex;
    std::condition_variable m_condition;
    std::deque<Delivery> m_queue;
    std::thread m_thread;
    bool m_accepting = false;
};

/** @brief Pending 预留仅在队列接纳后提交；借用 jobId 的生命周期覆盖守卫。 */
class JobService::AdmissionGuard
{
public:
    AdmissionGuard(JobRegistry& registry, const std::string& jobId) noexcept
        : m_registry(registry)
        , m_jobId(jobId)
    {
    }
    ~AdmissionGuard()
    {
        if (!m_committed) {
            m_registry.RemovePendingJob(m_jobId);
        }
    }
    AdmissionGuard(const AdmissionGuard&) = delete;
    AdmissionGuard& operator=(const AdmissionGuard&) = delete;
    void Commit() noexcept { m_committed = true; }

private:
    JobRegistry& m_registry;
    const std::string& m_jobId;
    bool m_committed = false;
};

JobService::JobService(
    JobRegistry& jobs, WorkerService& workers, JobExecutionPort execution, JobServiceOptions options,
    JobIdGenerator idGenerator
)
    : m_jobRegistry(jobs)
    , m_workerService(workers)
    , m_executionPort(std::move(execution))
    , m_options(options)
    , m_jobIdGenerator(idGenerator ? std::move(idGenerator) : JobIdGenerator([] { return GenerateUuidV4(); }))
    , m_executor(m_options.executor)
    , m_resultWriter(std::make_unique<ResultWriter>(m_options.executor.maxInflight))
{
    if (!m_executionPort.execute || m_options.executor.maxInflight == 0 || m_options.executor.queueCapacity == 0 ||
        m_options.executor.queueMaxPayloadBytes < m_options.maxPayloadBytes || m_options.maxPayloadBytes == 0) {
        throw std::invalid_argument("Job 执行端口、数量与字节容量无效");
    }
    m_options.sweepInterval = std::clamp(
        m_options.sweepInterval, std::chrono::milliseconds(1),
        std::chrono::milliseconds(std::numeric_limits<std::int64_t>::max() / 1000)
    );
}
JobService::~JobService()
{
    Stop();
}

std::optional<JobRecord> JobService::CancelJob(const std::string& jobId)
{
    if (m_jobRegistry.CancelJob(jobId)) {
        m_executor.Cancel(jobId);
        if (m_executionPort.cancelRoot) {
            m_executionPort.cancelRoot(jobId, ExecutionCode::kCancelled);
        } else if (m_executionPort.finishRoot) {
            m_executionPort.finishRoot(jobId);
        }
    }
    return m_jobRegistry.FindJob(jobId);
}

TaskCoordinatorSnapshot JobService::TaskSnapshot() const
{
    return m_executionPort.taskSnapshot ? m_executionPort.taskSnapshot() : TaskCoordinatorSnapshot{};
}
data::DataStatistics JobService::DataSnapshot() const
{
    return m_executionPort.dataSnapshot ? m_executionPort.dataSnapshot() : data::DataStatistics{};
}
JobStartResult JobService::StartJob(ExecutionInvocation invocation, JobTimePoint deadline)
{
    if (invocation.request.input.ByteSize() > m_options.maxPayloadBytes || deadline <= JobTimePoint::clock::now()) {
        return {
            JobStartCode::kInvalidArgument,
            "输入超过平台大小上限，或接纳前执行期限已到",
            {},
            std::chrono::milliseconds::zero()
        };
    }
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        if (m_state != State::kRunning) {
            return {JobStartCode::kUnavailable, "Job 服务尚未启动或正在停止", {}, std::chrono::milliseconds::zero()};
        }
    }
    const auto selection = execution_contract::MakePluginSelection(invocation);
    const auto admission =
        m_workerService.CheckAdmission(selection, invocation.request.input.ByteSize(), invocation.maxResultBytes);
    const auto& outputSchema = admission.outputSchema;
    const bool knownRelease = admission.knownRelease;
    if (admission.operation && admission.operation->visibility != PluginOperationVisibility::kPublic) {
        return {
            JobStartCode::kInvalidArgument,
            "内部操作只能由有效 Workflow scope 调用",
            {},
            std::chrono::milliseconds::zero()
        };
    }
    if (!outputSchema) {
        return {
            knownRelease ? JobStartCode::kInvalidArgument : JobStartCode::kNotFound,
            knownRelease ? "没有单个插件容量配置支持本次输入与结果预算" : "没有匹配精确发布与操作合同的在线实现",
            {},
            std::chrono::milliseconds::zero()
        };
    }
    constexpr std::size_t kMaxIdAttempts = 3;
    for (std::size_t attempt = 0; attempt < kMaxIdAttempts; ++attempt) {
        const auto jobId = m_jobIdGenerator();
        if (!IsValidUuid(jobId)) {
            return {
                JobStartCode::kInternalError,
                "Job 标识生成器没有产生规范 UUID v4",
                {},
                std::chrono::milliseconds::zero()
            };
        }
        if (auto failure = m_jobRegistry.CreatePendingJob(jobId, invocation, *outputSchema, deadline)) {
            if (failure->code == ResultStoreCode::kDuplicate) {
                continue;
            }
            JobStartCode code = JobStartCode::kUnavailable;
            if (failure->code == ResultStoreCode::kInvalidArgument) {
                code = JobStartCode::kInvalidArgument;
            } else if (failure->code == ResultStoreCode::kStorageError) {
                code = JobStartCode::kStorageError;
            }
            return {code, failure->message, {}, std::chrono::milliseconds::zero()};
        }
        AdmissionGuard admission(m_jobRegistry, jobId);
        if (m_executionPort.admitRoot) {
            try {
                if (auto failure = m_executionPort.admitRoot(jobId, invocation, deadline)) {
                    return {
                        failure->Code() == ExecutionCode::kUnavailable ? JobStartCode::kUnavailable
                                                                       : JobStartCode::kInvalidArgument,
                        failure->Message(),
                        {},
                        std::chrono::milliseconds::zero()
                    };
                }
            } catch (...) {
                if (m_executionPort.finishRoot) {
                    m_executionPort.finishRoot(jobId);
                }
                return {JobStartCode::kInternalError, "无法冻结根任务树", {}, std::chrono::milliseconds::zero()};
            }
        }
        const auto inputBytes = invocation.request.input.ByteSize();
        bool accepted = false;
        try {
            accepted = m_executor.TrySubmit(
                [this, jobId, deadline, invocation = std::move(invocation)](ExecutionDone done) mutable {
                    if (!m_jobRegistry.MarkRunning(jobId)) {
                        done(ExecutionOutcome::Failed(ExecutionCode::kTimeout, "排队期间 Job 执行期限已到"));
                        return;
                    }
                    Dispatch(
                        std::move(invocation), deadline,
                        [this, done = std::move(done)](ExecutionOutcome outcome) mutable {
                            m_resultWriter->Submit(std::move(outcome), std::move(done));
                        }
                    );
                },
                [this, jobId](ExecutionOutcome outcome) {
                    if (m_executionPort.cancelRoot &&
                        (outcome.Code() == ExecutionCode::kTimeout || outcome.Code() == ExecutionCode::kCancelled ||
                         outcome.Code() == ExecutionCode::kStopping)) {
                        m_executionPort.cancelRoot(jobId, outcome.Code());
                    }
                    if (m_executionPort.finishRoot) {
                        m_executionPort.finishRoot(jobId);
                    }
                    m_jobRegistry.CompleteJob(jobId, std::move(outcome));
                },
                [this, jobId] {
                    m_jobRegistry.FailPendingJob(jobId);
                    if (m_executionPort.finishRoot) {
                        m_executionPort.finishRoot(jobId);
                    }
                },
                inputBytes, jobId
            );
        } catch (...) {
            if (m_executionPort.finishRoot) {
                m_executionPort.finishRoot(jobId);
            }
            return {JobStartCode::kInternalError, "无法建立 Job 派发状态", {}, std::chrono::milliseconds::zero()};
        }
        if (!accepted) {
            if (m_executionPort.finishRoot) {
                m_executionPort.finishRoot(jobId);
            }
            return {
                JobStartCode::kUnavailable,
                "Job 队列数量或字节容量已满，任务未接纳",
                {},
                std::chrono::milliseconds::zero()
            };
        }
        admission.Commit();
        return {JobStartCode::kOk, "Job 已接纳", jobId, m_jobRegistry.ResultRetention()};
    }
    return {JobStartCode::kInternalError, "无法生成唯一 Job 标识", {}, std::chrono::milliseconds::zero()};
}
void JobService::Dispatch(ExecutionInvocation invocation, JobTimePoint deadline, ExecutionDone done)
{
    struct DispatchCall
    {
        DispatchCall(ExecutionDone completion, WorkerReservation reserved, WorkerService& service)
            : done(std::move(completion))
            , reservation(std::move(reserved))
            , workers(service)
            , target(reservation.Target())
        {
        }
        void Complete(ExecutionOutcome outcome)
        {
            ExecutionDone completion;
            {
                std::lock_guard<std::mutex> lock(mutex);
                completion = std::move(done);
            }
            if (!completion) {
                return;
            }
            if (outcome.Code() == ExecutionCode::kTransportFailure ||
                outcome.Code() == ExecutionCode::kInstanceMismatch) {
                try {
                    workers.InvalidateSession(target);
                } catch (...) {
                    ERRLOG("Worker 会话失效通知异常，继续交付 Job 完成权");
                }
            }
            try {
                completion(std::move(outcome));
            } catch (...) {
                ERRLOG("Job 完成回调异常，已隔离边界");
            }
        }
        std::mutex mutex;
        ExecutionDone done;
        WorkerReservation reservation;
        WorkerService& workers;
        WorkerDispatchTarget target;
    };
    std::shared_ptr<DispatchCall> call;
    try {
        auto reserved = m_workerService.ReserveWorker(
            execution_contract::MakePluginSelection(invocation), invocation.request.input.ByteSize(),
            invocation.maxResultBytes
        );
        if (std::holds_alternative<ReserveFailure>(reserved)) {
            const bool missing = std::get<ReserveFailure>(reserved) == ReserveFailure::kNotFound;
            done(ExecutionOutcome::Failed(
                missing ? ExecutionCode::kNotFound : ExecutionCode::kUnavailable,
                missing ? "精确发布的可用实现已离线" : "支持该发布的 Worker 在途容量已满"
            ));
            return;
        }
        call = std::make_shared<DispatchCall>(done, std::get<WorkerReservation>(std::move(reserved)), m_workerService);
        m_executionPort.execute(call->target, std::move(invocation), deadline, [call](ExecutionOutcome outcome) {
            call->Complete(std::move(outcome));
        });
    } catch (const std::exception& error) {
        auto failure = ExecutionOutcome::Failed(
            ExecutionCode::kInternal, "Job 发起异常：" + std::string(error.what()), {}, std::nullopt, call != nullptr
        );
        if (call) {
            call->Complete(std::move(failure));
        } else {
            done(std::move(failure));
        }
    } catch (...) {
        auto failure = ExecutionOutcome::Failed(
            ExecutionCode::kInternal, "Job 发起发生未知异常", {}, std::nullopt, call != nullptr
        );
        if (call) {
            call->Complete(std::move(failure));
        } else {
            done(std::move(failure));
        }
    }
}
std::optional<JobRecord> JobService::GetJob(const std::string& jobId)
{
    if (m_executionPort.rootProgress) {
        if (auto progress = m_executionPort.rootProgress(jobId)) {
            m_jobRegistry.UpdateProgress(jobId, std::move(*progress));
        }
    }
    return m_jobRegistry.FindJob(jobId);
}
JobResultReadResult JobService::GetResult(const std::string& jobId)
{
    return m_jobRegistry.AcquireResult(jobId);
}
std::size_t JobService::JobCount() const
{
    return m_jobRegistry.JobCount();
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
    bool started = m_resultWriter->Start() && m_executor.Start();
    if (started) {
        started = bthread_start_background(&m_sweepBthread, nullptr, &JobService::SweepRoutine, this) == 0;
    }
    if (!started) {
        m_executor.Stop();
        m_resultWriter->Stop();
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
    // 在途凭证保持到文件写入完成；写入线程必须晚于派发器排空停止。
    m_executor.Stop();
    m_resultWriter->Stop();
    bthread_join(m_sweepBthread, nullptr);
    lock.lock();
    m_state = State::kStopped;
    m_condition.notify_all();
}
void* JobService::SweepRoutine(void* argument)
{
    auto& service = *static_cast<JobService*>(argument);
    std::unique_lock<bthread::Mutex> lock(service.m_mutex);
    while (service.m_state == State::kStarting) {
        service.m_condition.wait(lock);
    }
    while (service.m_state == State::kRunning) {
        lock.unlock();
        try {
            const auto expired = service.m_jobRegistry.CleanupTerminalJobs();
            for (const auto& id : expired.timedOutJobIds) {
                if (service.m_executionPort.cancelRoot) {
                    service.m_executionPort.cancelRoot(id, ExecutionCode::kTimeout);
                }
            }
        } catch (...) {
            ERRLOG("Job 期限清理异常");
        }
        lock.lock();
        if (service.m_state == State::kRunning) {
            service.m_condition.wait_for(lock, service.m_options.sweepInterval.count() * 1000);
        }
    }
    return nullptr;
}
}  // namespace dcp
