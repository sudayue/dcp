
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
#include <variant>

#include "infra/identity/Uuid.h"
#include "infra/log/Log.h"

namespace dcp {
using execution_contract::ExecutionCall;
using execution_contract::ExecutionCode;
using execution_contract::ExecutionDone;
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
    template <typename TResult>
    void Submit(TResult outcome, std::function<void(TResult)> done)
    {
        Delivery delivery = DeliveryFor<TResult>{std::move(outcome), std::move(done)};
        if (!std::visit([](const auto& entry) { return entry.outcome.IsSucceeded(); }, delivery)) {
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
        std::visit(
            [](auto& entry) {
                using Outcome = std::decay_t<decltype(entry.outcome)>;
                entry.outcome = Outcome::Failed(ExecutionCode::kInternal, "无法调度结果写入，Job 失败");
            },
            delivery
        );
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
    template <typename TResult>
    struct DeliveryFor
    {
        TResult outcome;
        std::function<void(TResult)> done;
    };
    using Delivery = std::variant<DeliveryFor<ExecutionOutcome>, DeliveryFor<TaskOutcome>>;
    static_assert(std::is_nothrow_move_constructible_v<Delivery>);
    static void Deliver(Delivery delivery) noexcept
    {
        try {
            std::visit([](auto& entry) { entry.done(std::move(entry.outcome)); }, delivery);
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
    JobRegistry& jobs, TaskCoordinator& coordinator, JobServiceOptions options, JobIdGenerator idGenerator
)
    : m_jobRegistry(jobs)
    , m_coordinator(coordinator)
    , m_options(options)
    , m_jobIdGenerator(idGenerator ? std::move(idGenerator) : JobIdGenerator([] { return GenerateUuidV4(); }))
    , m_executor(m_options.executor)
    , m_resultWriter(std::make_unique<ResultWriter>(m_options.executor.maxInflight))
{
    if (m_options.executor.maxInflight == 0 || m_options.executor.queueCapacity == 0 ||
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
        m_coordinator.CancelRoot(jobId, ExecutionCode::kCancelled);
    }
    return m_jobRegistry.FindJob(jobId);
}

JobStartResult JobService::StartJob(ExecutionCall invocation, JobTimePoint deadline)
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
    const auto admission = m_coordinator.InspectRoot(invocation);
    if (const auto* failure = std::get_if<NodeAdmissionFailure>(&admission)) {
        switch (*failure) {
            case NodeAdmissionFailure::kContractNotFound:
                return {
                    JobStartCode::kNotFound,
                    "没有匹配精确发布与操作合同的在线实现",
                    {},
                    std::chrono::milliseconds::zero()
                };
            case NodeAdmissionFailure::kOperationDisabled:
                return {
                    JobStartCode::kInvalidArgument, "当前没有实例启用所请求操作", {}, std::chrono::milliseconds::zero()
                };
            case NodeAdmissionFailure::kBudgetUnsupported:
            case NodeAdmissionFailure::kCapacityUnsupported:
                return {
                    JobStartCode::kInvalidArgument,
                    "没有单个插件容量配置支持本次输入与结果预算",
                    {},
                    std::chrono::milliseconds::zero()
                };
        }
    }
    const auto& operation = std::get<PluginOperation>(admission);
    if (operation.visibility != PluginOperationVisibility::kPublic) {
        return {
            JobStartCode::kInvalidArgument,
            "内部操作只能由有效 Workflow taskId 调用",
            {},
            std::chrono::milliseconds::zero()
        };
    }
    const auto& outputSchema = operation.output;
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
        if (auto failure = m_jobRegistry.CreatePendingJob(jobId, invocation, outputSchema, deadline)) {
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
        AdmissionGuard pendingAdmission(m_jobRegistry, jobId);
        {
            try {
                if (auto failure = m_coordinator.AdmitRoot(jobId, invocation, deadline, outputSchema)) {
                    return {
                        failure->Code() == ExecutionCode::kUnavailable ? JobStartCode::kUnavailable
                                                                       : JobStartCode::kInvalidArgument,
                        failure->message,
                        {},
                        std::chrono::milliseconds::zero()
                    };
                }
            } catch (...) {
                m_coordinator.FinishRoot(jobId);
                return {JobStartCode::kInternalError, "无法冻结根任务树", {}, std::chrono::milliseconds::zero()};
            }
        }
        const auto inputBytes = invocation.request.input.ByteSize();
        bool accepted = false;
        try {
            if (m_coordinator.HasTaskDelivery()) {
                accepted = m_executor.TrySubmitTask(
                    [this, jobId, deadline,
                     pending = std::make_shared<ExecutionCall>(std::move(invocation))](TaskDone done) mutable {
                        if (!m_jobRegistry.MarkRunning(jobId)) {
                            done(TaskOutcome::Failed(
                                ExecutionCode::kTimeout, "排队期间 Job 执行期限已到",
                                execution_contract::ExecutionFact::kNotStarted
                            ));
                            return;
                        }
                        DispatchTask(
                            jobId, std::move(*pending), deadline,
                            [this, done = std::move(done)](TaskOutcome outcome) mutable {
                                m_resultWriter->Submit(std::move(outcome), std::move(done));
                            }
                        );
                    },
                    [this, jobId](TaskOutcome outcome) {
                        if (outcome.Code() == ExecutionCode::kTimeout || outcome.Code() == ExecutionCode::kCancelled ||
                            outcome.Code() == ExecutionCode::kStopping) {
                            m_coordinator.CancelRoot(jobId, outcome.Code());
                        }
                        m_coordinator.FinishRoot(jobId);
                        m_jobRegistry.CompleteTask(jobId, std::move(outcome));
                    },
                    [this, jobId] {
                        m_jobRegistry.FailPendingJob(jobId);
                        m_coordinator.FinishRoot(jobId);
                    },
                    inputBytes, jobId
                );
            } else {
                accepted = m_executor.TrySubmit(
                    [this, jobId, deadline,
                     pending = std::make_shared<ExecutionCall>(std::move(invocation))](ExecutionDone done) mutable {
                        if (!m_jobRegistry.MarkRunning(jobId)) {
                            done(ExecutionOutcome::Failed(ExecutionCode::kTimeout, "排队期间 Job 执行期限已到"));
                            return;
                        }
                        Dispatch(
                            jobId, std::move(*pending), deadline,
                            [this, done = std::move(done)](ExecutionOutcome outcome) mutable {
                                m_resultWriter->Submit(std::move(outcome), std::move(done));
                            }
                        );
                    },
                    [this, jobId](ExecutionOutcome outcome) {
                        if ((outcome.Code() == ExecutionCode::kTimeout || outcome.Code() == ExecutionCode::kCancelled ||
                             outcome.Code() == ExecutionCode::kStopping)) {
                            m_coordinator.CancelRoot(jobId, outcome.Code());
                        }
                        m_coordinator.FinishRoot(jobId);
                        m_jobRegistry.CompleteJob(jobId, std::move(outcome));
                    },
                    [this, jobId] {
                        m_jobRegistry.FailPendingJob(jobId);
                        m_coordinator.FinishRoot(jobId);
                    },
                    inputBytes, jobId
                );
            }
        } catch (...) {
            m_coordinator.FinishRoot(jobId);
            return {JobStartCode::kInternalError, "无法建立 Job 派发状态", {}, std::chrono::milliseconds::zero()};
        }
        if (!accepted) {
            m_coordinator.FinishRoot(jobId);
            return {
                JobStartCode::kUnavailable,
                "Job 队列数量或字节容量已满，任务未接纳",
                {},
                std::chrono::milliseconds::zero()
            };
        }
        pendingAdmission.Commit();
        return {JobStartCode::kOk, "Job 已接纳", jobId, m_jobRegistry.ResultRetention()};
    }
    return {JobStartCode::kInternalError, "无法生成唯一 Job 标识", {}, std::chrono::milliseconds::zero()};
}
void JobService::Dispatch(const std::string& jobId, ExecutionCall invocation, JobTimePoint deadline, ExecutionDone done)
{
    m_coordinator.ExecuteRoot(jobId, std::move(invocation), deadline, std::move(done));
}
void JobService::DispatchTask(const std::string& jobId, ExecutionCall invocation, JobTimePoint deadline, TaskDone done)
{
    m_coordinator.ExecuteRootTask(
        jobId, std::move(invocation), deadline,
        [registry = &m_jobRegistry, jobId](PayloadSchema schema, std::size_t bytes, std::string_view digest) {
            return registry->ReceiveResult(jobId, std::move(schema), bytes, digest);
        },
        std::move(done)
    );
}
std::optional<JobRecord> JobService::GetJob(const std::string& jobId)
{
    if (auto progress = m_coordinator.RootProgress(jobId)) {
        m_jobRegistry.UpdateProgress(jobId, std::move(*progress));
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
                service.m_coordinator.CancelRoot(id, ExecutionCode::kTimeout);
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
