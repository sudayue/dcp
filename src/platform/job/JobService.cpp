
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
#include "node/NodeService.h"

namespace dcp {
using execution_contract::ExecutionCode;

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
    void Submit(TaskOutcome outcome, std::shared_ptr<const TaskDone> done)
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
        delivery.outcome = TaskOutcome::Failed(ExecutionCode::kInternal, "无法调度结果写入，Job 失败");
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
        TaskOutcome outcome;
        // 与根调用共持同一完成对象；结果写入不能移走根调用的真实尾部凭证。
        std::shared_ptr<const TaskDone> done;
    };
    static_assert(std::is_nothrow_move_constructible_v<Delivery>);
    static void Deliver(Delivery delivery) noexcept
    {
        try {
            (*delivery.done)(std::move(delivery.outcome));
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
    JobRegistry& jobs, TaskCoordinator& coordinator, NodeService& nodes, JobServiceOptions options,
    JobIdGenerator idGenerator
)
    : m_jobRegistry(jobs)
    , m_coordinator(coordinator)
    , m_nodes(nodes)
    , m_options(options)
    , m_jobIdGenerator(idGenerator ? std::move(idGenerator) : JobIdGenerator([] { return GenerateUuidV4(); }))
    , m_executor(m_options.executor)
    , m_resultWriter(std::make_unique<ResultWriter>(m_jobRegistry.MaxAdmittedJobs()))
{
    if (m_options.executor.queueCapacity == 0 || m_options.executor.queueMaxPayloadSize < m_options.maxPayloadSize ||
        m_options.maxPayloadSize == 0 || m_options.maxResultSize == 0) {
        throw std::invalid_argument("Job 执行端口、数量与字节容量无效");
    }
    const auto maxSweepInterval = std::chrono::milliseconds(std::numeric_limits<std::int64_t>::max() / 1000);
    m_options.sweepInterval = std::clamp(m_options.sweepInterval, std::chrono::milliseconds(1), maxSweepInterval);
}
JobService::~JobService()
{
    Stop();
}

RootInvocationResult JobService::InvokeRoot(RootInvocationRequest request)
{
    std::string jobId;
    try {
        auto selection = m_nodes.PrepareRoot(
            request.pluginId, request.inputEncoding, request.inputData.size(), m_options.maxResultSize
        );
        if (const auto* failure = std::get_if<RootSelectionFailure>(&selection)) {
            switch (*failure) {
                case RootSelectionFailure::kReleaseNotFound:
                    return RootInvocationFailure{
                        RootInvocationFailureCode::kNotFound, "没有该插件的在线发布", {}, JobFailureStage::kNone
                    };
                case RootSelectionFailure::kNoDefaultOperation:
                    return RootInvocationFailure{
                        RootInvocationFailureCode::kInvalidArgument,
                        "最高在线发布没有可确定的默认计算入口",
                        {},
                        JobFailureStage::kNone
                    };
                case RootSelectionFailure::kCapacityUnsupported:
                    return RootInvocationFailure{
                        RootInvocationFailureCode::kUnavailable,
                        "最高在线发布的操作未启用或不支持输入容量",
                        {},
                        JobFailureStage::kNone
                    };
                case RootSelectionFailure::kEncodingMismatch:
                    return RootInvocationFailure{
                        RootInvocationFailureCode::kEncodingMismatch,
                        "Content-Type 与操作输入编码不匹配",
                        {},
                        JobFailureStage::kNone
                    };
            }
        }
        PreparedRootCall prepared;
        prepared.selected = std::get<RootSelection>(std::move(selection));
        prepared.requestId = GenerateUuidV4();
        prepared.inputData = std::move(request.inputData);
        prepared.deadline = request.deadline;
        if (request.stopRequested && request.stopRequested()) {
            return RootInvocationFailure{
                RootInvocationFailureCode::kCancelled, "根调用已断连或正在停止，未接纳计算", {}, JobFailureStage::kNone
            };
        }
        auto started = StartJob(std::move(prepared));
        jobId = std::move(started.jobId);
        // StartJob 已接管正文，或已销毁拒绝接纳的正文；通知不延后到等待完成。
        if (request.inputTransferred) {
            request.inputTransferred();
        }
        if (started.code != JobStartCode::kOk) {
            RootInvocationFailureCode code = RootInvocationFailureCode::kInternal;
            switch (started.code) {
                case JobStartCode::kInvalidArgument:
                    code = RootInvocationFailureCode::kInvalidArgument;
                    break;
                case JobStartCode::kNotFound:
                    code = RootInvocationFailureCode::kNotFound;
                    break;
                case JobStartCode::kUnavailable:
                    code = RootInvocationFailureCode::kUnavailable;
                    break;
                case JobStartCode::kStorageError:
                    code = RootInvocationFailureCode::kStorage;
                    break;
                case JobStartCode::kInternalError:
                case JobStartCode::kOk:
                    break;
            }
            return RootInvocationFailure{code, started.message, {}, JobFailureStage::kNone};
        }
        auto waited = WaitForCompletion(jobId, request.deadline, request.stopRequested);
        const auto* failure = std::get_if<JobWaitFailure>(&waited);
        if (!failure) {
            return ReadRootResult(std::get<JobRecord>(std::move(waited)));
        }
        const auto reason =
            failure->code == JobWaitCode::kTimedOut ? ExecutionCode::kTimeout : ExecutionCode::kCancelled;
        auto cancelled = CancelJob(jobId, reason);
        if (!cancelled) {
            return RootInvocationFailure{
                RootInvocationFailureCode::kInternal, failure->message, {}, JobFailureStage::kNone
            };
        }
        if (cancelled->state != JobState::kSucceeded || reason == ExecutionCode::kTimeout) {
            return ReadRootResult(std::move(*cancelled));
        }
        return RootInvocationFailure{
            RootInvocationFailureCode::kCancelled, "根调用同步等待已断连或正在停止", std::move(cancelled),
            JobFailureStage::kCancellation
        };
    } catch (...) {
        if (!jobId.empty()) {
            auto cancelled = CancelJob(jobId);
            if (cancelled) {
                return RootInvocationFailure{
                    RootInvocationFailureCode::kInternal, "根调用处理失败", std::move(cancelled),
                    JobFailureStage::kShutdown
                };
            }
        }
        return RootInvocationFailure{
            RootInvocationFailureCode::kInternal, "根调用处理失败", {}, JobFailureStage::kNone
        };
    }
}

RootInvocationResult JobService::ReadRootResult(JobRecord record)
{
    if (record.state != JobState::kSucceeded) {
        return RootInvocationFailure{
            RootInvocationFailureCode::kExecution, record.errorMessage, std::move(record), JobFailureStage::kNone
        };
    }
    auto read = GetResult(record.jobId);
    if (const auto* failure = std::get_if<JobResultFailure>(&read)) {
        const auto code = failure->code == JobResultCode::kUnavailable ? RootInvocationFailureCode::kUnavailable
                                                                       : RootInvocationFailureCode::kStorage;
        return RootInvocationFailure{code, failure->message, std::move(record), JobFailureStage::kStorage};
    }
    if (!record.result) {
        return RootInvocationFailure{
            RootInvocationFailureCode::kStorage, "成功 Job 缺少结果元数据", std::move(record), JobFailureStage::kStorage
        };
    }
    return RootInvocationSuccess{std::move(record), std::get<JobResultLease>(std::move(read))};
}

std::optional<JobRecord> JobService::CancelJob(const std::string& jobId, ExecutionCode reason)
{
    if (m_jobRegistry.CancelJob(jobId, reason)) {
        m_executor.Cancel(jobId);
        m_coordinator.CancelRoot(jobId, reason);
    }
    return m_jobRegistry.FindJob(jobId);
}

JobStartResult JobService::StartJob(PreparedRootCall prepared)
{
    const auto deadline = prepared.deadline;
    if (prepared.inputData.size() > m_options.maxPayloadSize || deadline <= JobTimePoint::clock::now()) {
        return {JobStartCode::kInvalidArgument, "输入超过平台大小上限，或接纳前执行期限已到", {}};
    }
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        if (m_state != State::kRunning) {
            return {JobStartCode::kUnavailable, "Job 服务尚未启动或正在停止", {}};
        }
    }
    constexpr std::size_t kMaxIdAttempts = 3;
    for (std::size_t attempt = 0; attempt < kMaxIdAttempts; ++attempt) {
        const auto jobId = m_jobIdGenerator();
        if (!IsValidUuid(jobId)) {
            return {JobStartCode::kInternalError, "Job 标识生成器没有产生规范 UUID v4", {}};
        }
        if (auto failure = m_jobRegistry.CreatePendingJob(jobId, prepared)) {
            if (failure->code == ResultStoreCode::kDuplicate) {
                continue;
            }
            JobStartCode code = JobStartCode::kUnavailable;
            if (failure->code == ResultStoreCode::kInvalidArgument) {
                code = JobStartCode::kInvalidArgument;
            } else if (failure->code == ResultStoreCode::kStorageError) {
                code = JobStartCode::kStorageError;
            }
            return {code, failure->message, {}};
        }
        AdmissionGuard pendingAdmission(m_jobRegistry, jobId);
        {
            try {
                const RootTaskAdmission admission{
                    prepared.requestId, prepared.selected, prepared.deadline, prepared.inputData.size()
                };
                if (auto failure = m_coordinator.AdmitRoot(jobId, admission)) {
                    return {
                        failure->Code() == ExecutionCode::kNotFound ? JobStartCode::kNotFound
                                                                    : JobStartCode::kUnavailable,
                        failure->message,
                        {}
                    };
                }
            } catch (...) {
                m_coordinator.FinishRoot(jobId);
                return {JobStartCode::kInternalError, "无法冻结根任务树", {}};
            }
        }
        const auto inputSize = prepared.inputData.size();
        bool accepted = false;
        try {
            auto pendingInput = std::make_shared<payload::Payload>(std::move(prepared.inputData));
            JobExecutor::TaskStart startTask = [this, jobId, pending = std::move(pendingInput)](TaskDone done) mutable {
                // 一个完成对象同时覆盖结果写入与实际执行回调尾部。只共享对象，
                // 不复制函数，也不因逻辑终态已写入而提前释放 JobExecutor 的在途凭证。
                auto completion = std::make_shared<const TaskDone>(std::move(done));
                TaskDone writeResult = [this, completion = std::move(completion)](TaskOutcome outcome) {
                    m_resultWriter->Submit(std::move(outcome), completion);
                };
                return Dispatch(jobId, *pending, std::move(writeResult));
            };
            TaskDone completeTask = [this, jobId](TaskOutcome outcome) {
                if (outcome.Code() == ExecutionCode::kTimeout || outcome.Code() == ExecutionCode::kCancelled ||
                    outcome.Code() == ExecutionCode::kStopping) {
                    m_coordinator.CancelRoot(jobId, outcome.Code());
                }
                m_coordinator.FinishRoot(jobId);
                m_jobRegistry.CompleteTask(jobId, std::move(outcome));
            };
            std::function<void()> cancelPendingTask = [this, jobId] {
                m_jobRegistry.FailPendingJob(jobId);
                m_coordinator.FinishRoot(jobId);
            };
            accepted = m_executor.TrySubmit(
                std::move(startTask), std::move(completeTask), std::move(cancelPendingTask), inputSize, jobId
            );
        } catch (...) {
            m_coordinator.FinishRoot(jobId);
            return {JobStartCode::kInternalError, "无法建立 Job 派发状态", {}};
        }
        if (!accepted) {
            m_coordinator.FinishRoot(jobId);
            return {JobStartCode::kUnavailable, "Job 队列数量或字节容量已满，任务未接纳", {}};
        }
        pendingAdmission.Commit();
        return {JobStartCode::kOk, "Job 已接纳", jobId};
    }
    return {JobStartCode::kInternalError, "无法生成唯一 Job 标识", {}};
}
bool JobService::Dispatch(const std::string& jobId, payload::Payload& input, TaskDone done)
{
    TaskCoordinator::RootExecutionCallbacks callbacks;
    callbacks.receiveResult = [registry = &m_jobRegistry, jobId](PayloadEncoding encoding, std::size_t bytes) {
        return registry->ReceiveResult(jobId, encoding, bytes);
    };
    callbacks.done = std::move(done);
    callbacks.onDispatch = [this, jobId] { return m_jobRegistry.MarkRunning(jobId); };
    return m_coordinator.TryExecuteRoot(jobId, input, std::move(callbacks));
}
void JobService::NotifyCapacityChanged()
{
    m_executor.Wake();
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
JobWaitResult JobService::WaitForCompletion(
    const std::string& jobId, JobTimePoint deadline, const std::function<bool()>& stopRequested
)
{
    return m_jobRegistry.WaitForCompletion(jobId, deadline, stopRequested);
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
                service.m_executor.Cancel(id);
                service.m_coordinator.CancelRoot(id, ExecutionCode::kTimeout);
                service.m_coordinator.FinishRoot(id);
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
