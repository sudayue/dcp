
#include "JobService.h"

#include <algorithm>
#include <chrono>
#include <exception>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <utility>
#include <variant>

#include <butil/memory/scope_guard.h>

#include "infra/identity/Uuid.h"
#include "infra/log/Log.h"
#include "node/NodeService.h"

namespace dcp {
using execution_contract::ExecutionCode;

JobService::JobService(
    JobRegistry& jobs, TaskCoordinator& coordinator, NodeService& nodes, JobServiceOptions options,
    JobIdGenerator idGenerator
)
    : m_jobRegistry(jobs)
    , m_coordinator(coordinator)
    , m_nodes(nodes)
    , m_options(std::move(options))
    , m_jobIdGenerator(idGenerator ? std::move(idGenerator) : JobIdGenerator([] { return GenerateUuidV4(); }))
    , m_executor(m_options.executor)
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
    std::string resultToken;
    auto releaseResult = butil::MakeScopeGuard([this, &jobId, &resultToken] {
        if (!jobId.empty()) {
            m_jobRegistry.ReleaseResult(jobId, resultToken);
        }
    });
    try {
        auto selection = m_nodes.PrepareRoot(
            {request.pluginId, request.inputEncoding, request.inputData.size(), m_options.maxResultSize,
             request.requestedOutputEncoding}
        );
        if (const auto* failure = std::get_if<RootSelectionFailure>(&selection)) {
            switch (*failure) {
                case RootSelectionFailure::kReleaseNotFound:
                    return RootInvocationFailure{RootInvocationFailureCode::kNotFound, "没有该插件的在线发布", {}};
                case RootSelectionFailure::kNoDefaultOperation:
                    return RootInvocationFailure{
                        RootInvocationFailureCode::kInvalidArgument, "最高在线发布没有可确定的默认计算入口", {}
                    };
                case RootSelectionFailure::kCapacityUnsupported:
                    return RootInvocationFailure{
                        RootInvocationFailureCode::kUnavailable, "最高在线发布的操作未启用或不支持输入容量", {}
                    };
                case RootSelectionFailure::kOutputNotAcceptable:
                    return RootInvocationFailure{
                        RootInvocationFailureCode::kOutputNotAcceptable, "此操作不支持请求的输出编码", {}
                    };
                case RootSelectionFailure::kEncodingMismatch:
                    return RootInvocationFailure{
                        RootInvocationFailureCode::kEncodingMismatch, "Content-Type 与操作输入编码不匹配", {}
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
                RootInvocationFailureCode::kCancelled, "根调用已断连或正在停止，未接纳计算", {}
            };
        }
        auto started = StartJob(std::move(prepared));
        jobId = std::move(started.jobId);
        resultToken = std::move(started.resultToken);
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
                case JobStartCode::kInternalError:
                case JobStartCode::kOk:
                    break;
            }
            return RootInvocationFailure{code, std::move(started.message), {}};
        }
        auto waited = WaitForCompletion(jobId, request.deadline, request.stopRequested, resultToken);
        auto* failure = std::get_if<JobWaitFailure>(&waited);
        if (!failure) {
            return ReadRootResult(std::get<JobRecord>(std::move(waited)));
        }
        const auto reason =
            failure->code == JobWaitCode::kTimedOut ? ExecutionCode::kTimeout : ExecutionCode::kCancelled;
        auto cancelled = CancelJob(jobId, reason, resultToken);
        if (!cancelled) {
            return RootInvocationFailure{RootInvocationFailureCode::kInternal, std::move(failure->message), {}};
        }
        if (cancelled->State() != JobState::kSucceeded || reason == ExecutionCode::kTimeout) {
            return ReadRootResult(std::move(*cancelled));
        }
        return RootInvocationFailure{
            RootInvocationFailureCode::kCancelled, "根调用同步等待已断连或正在停止", std::move(cancelled)
        };
    } catch (...) {
        if (!jobId.empty()) {
            auto cancelled = CancelJob(jobId, ExecutionCode::kCancelled, resultToken);
            if (cancelled) {
                return RootInvocationFailure{
                    RootInvocationFailureCode::kInternal, "根调用处理失败", std::move(cancelled)
                };
            }
        }
        return RootInvocationFailure{RootInvocationFailureCode::kInternal, "根调用处理失败", {}};
    }
}

RootInvocationResult JobService::ReadRootResult(JobRecord record)
{
    if (record.State() != JobState::kSucceeded) {
        return RootInvocationFailure{
            RootInvocationFailureCode::kExecution, record.Failure()->message, std::move(record)
        };
    }
    auto read = GetResult(record.jobId, record.resultToken);
    if (auto* failure = std::get_if<JobResultFailure>(&read)) {
        return RootInvocationFailure{
            RootInvocationFailureCode::kInternal, std::move(failure->message), std::move(record)
        };
    }
    return RootInvocationSuccess{std::move(record), std::get<JobResult>(std::move(read))};
}

std::optional<JobRecord> JobService::CancelJob(
    const std::string& jobId, ExecutionCode reason, std::string_view expectedToken
)
{
    if (m_jobRegistry.CancelJob(jobId, reason, expectedToken)) {
        m_executor.Cancel(jobId);
        m_coordinator.CancelRoot(jobId, reason);
    }
    auto record = m_jobRegistry.FindJob(jobId);
    if (record && !expectedToken.empty() && record->resultToken != expectedToken) {
        return std::nullopt;
    }
    return record;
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
    const auto inputSize = prepared.inputData.size();
    std::shared_ptr<payload::Payload> pendingInput;
    try {
        pendingInput = std::make_shared<payload::Payload>(std::move(prepared.inputData));
    } catch (...) {
        return {JobStartCode::kInternalError, "无法建立根输入所有权", {}};
    }
    constexpr std::size_t kMaxIdAttempts = 3;
    for (std::size_t attempt = 0; attempt < kMaxIdAttempts; ++attempt) {
        const auto jobId = m_jobIdGenerator();
        if (!IsValidUuid(jobId)) {
            return {JobStartCode::kInternalError, "Job 标识生成器没有产生规范 UUID v4", {}};
        }
        if (auto failure = m_jobRegistry.CreatePendingJob(jobId, prepared)) {
            if (failure->code == JobAdmissionCode::kDuplicate) {
                continue;
            }
            JobStartCode code = JobStartCode::kUnavailable;
            if (failure->code == JobAdmissionCode::kInvalidArgument) {
                code = JobStartCode::kInvalidArgument;
            }
            return {code, std::move(failure->message), {}};
        }
        // jobId 覆盖守卫寿命；仅在队列接纳后取消回滚，其他退出释放 Pending 及结果预留。
        auto pendingAdmission = butil::MakeScopeGuard([&] { m_jobRegistry.RemovePendingJob(jobId); });
        {
            try {
                const RootTaskAdmission admission{prepared.requestId, prepared.selected, prepared.deadline, inputSize};
                if (auto failure = m_coordinator.AdmitRoot(jobId, admission)) {
                    return {
                        failure->Code() == ExecutionCode::kNotFound ? JobStartCode::kNotFound
                                                                    : JobStartCode::kUnavailable,
                        std::move(failure->message),
                        {}
                    };
                }
            } catch (...) {
                m_coordinator.FinishRoot(jobId);
                return {JobStartCode::kInternalError, "无法冻结根任务树", {}};
            }
        }
        const auto record = m_jobRegistry.FindJob(jobId);
        if (!record) {
            m_coordinator.FinishRoot(jobId);
            return {JobStartCode::kUnavailable, "Job 在派发前已清理", {}};
        }
        const auto resultToken = record->resultToken;
        bool accepted = false;
        try {
            JobExecutor::TaskStart startTask = [this, jobId, resultToken,
                                                pending = pendingInput](TaskDone done) mutable {
                return Dispatch(jobId, resultToken, *pending, std::move(done));
            };
            TaskDone completeTask = [this, jobId, resultToken](TaskOutcome outcome) {
                if (outcome.Code() == ExecutionCode::kTimeout || outcome.Code() == ExecutionCode::kCancelled ||
                    outcome.Code() == ExecutionCode::kStopping) {
                    m_coordinator.CancelRoot(jobId, outcome.Code());
                }
                m_coordinator.FinishRoot(jobId);
                auto fact = execution_contract::ExecutionFact::kUnspecified;
                if (const auto* failure = std::get_if<execution_contract::ExecutionFailure>(&outcome.value)) {
                    fact = failure->fact;
                }
                try {
                    m_jobRegistry.CompleteTask(jobId, std::move(outcome), resultToken);
                } catch (...) {
                    // 原子发布在异常前不改变状态；边界将本次失败通知等待者，不重试算法。
                    m_jobRegistry.CompleteTask(
                        jobId, TaskOutcome::Failed(ExecutionCode::kInternal, "完整结果交接发生异常", fact), resultToken
                    );
                }
            };
            std::function<void()> cancelPendingTask = [this, jobId, resultToken] {
                m_jobRegistry.FailPendingJob(jobId, resultToken);
                m_coordinator.FinishRoot(jobId);
            };
            accepted = m_executor.TrySubmit(
                {std::move(startTask), std::move(completeTask), std::move(cancelPendingTask), inputSize, jobId,
                 std::move(pendingInput)}
            );
        } catch (...) {
            m_coordinator.FinishRoot(jobId);
            return {JobStartCode::kInternalError, "无法建立 Job 派发状态", {}};
        }
        if (!accepted) {
            m_coordinator.FinishRoot(jobId);
            return {JobStartCode::kUnavailable, "Job 队列数量或字节容量已满，任务未接纳", {}};
        }
        pendingAdmission.dismiss();
        INFOLOG(
            "根计算已接纳：job_id=%s request_id=%s plugin_id=%s version=%s operation=%s input_bytes=%zu", jobId.c_str(),
            prepared.requestId.c_str(), prepared.selected.selection.release.pluginId.c_str(),
            prepared.selected.selection.release.version.c_str(), prepared.selected.selection.operation.c_str(),
            inputSize
        );
        return {JobStartCode::kOk, "Job 已接纳", jobId, resultToken};
    }
    return {JobStartCode::kInternalError, "无法生成唯一 Job 标识", {}};
}
bool JobService::Dispatch(
    const std::string& jobId, const std::string& resultToken, payload::Payload& input, TaskDone done
)
{
    TaskCoordinator::RootExecutionCallbacks callbacks;
    auto reservation = m_jobRegistry.ResultReservation(jobId, resultToken);
    callbacks.receiveResult = [this, jobId, resultToken, reservation = std::move(reservation)](
                                  PayloadEncoding encoding, std::size_t bytes
                              ) -> std::variant<payload::PayloadReceiver, storage::FileFailure> {
        // 显式捕获的 reservation 保活接收缓冲信用，直到流角色快照及接收器真实退出。
        (void)reservation;
        auto received = m_jobRegistry.ReceiveResult(jobId, encoding, bytes, resultToken);
        if (auto* receiver = std::get_if<payload::PayloadReceiver>(&received)) {
            return std::move(*receiver);
        }
        const auto& failure = std::get<JobResultReceiveFailure>(received);
        if (failure.code == ExecutionCode::kTimeout || failure.code == ExecutionCode::kCancelled ||
            failure.code == ExecutionCode::kStopping) {
            (void)CancelJob(jobId, failure.code, resultToken);
        } else {
            m_jobRegistry.CompleteTask(
                jobId,
                TaskOutcome::Failed(failure.code, failure.message, execution_contract::ExecutionFact::kMayContinue),
                resultToken
            );
        }
        return storage::FileFailure{storage::FileCode::kStorageError, failure.message};
    };
    callbacks.done = std::move(done);
    callbacks.onDispatch = [this, jobId, resultToken] { return m_jobRegistry.MarkRunning(jobId, resultToken); };
    return m_coordinator.TryExecuteRoot(jobId, input, std::move(callbacks));
}
void JobService::NotifyCapacityChanged()
{
    m_executor.Wake();
}
std::optional<JobRecord> JobService::GetJob(const std::string& jobId) const
{
    return m_jobRegistry.FindJob(jobId);
}
JobResultReadResult JobService::GetResult(const std::string& jobId, std::string_view expectedToken)
{
    return m_jobRegistry.AcquireResult(jobId, expectedToken);
}
JobWaitResult JobService::WaitForCompletion(
    const std::string& jobId, JobTimePoint deadline, const std::function<bool()>& stopRequested,
    std::string_view expectedToken
)
{
    return m_jobRegistry.WaitForCompletion(jobId, deadline, stopRequested, expectedToken);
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
    m_jobRegistry.OpenResults();
    lock.unlock();
    bool started = m_executor.Start();
    if (started) {
        started = bthread_start_background(&m_sweepBthread, nullptr, &JobService::SweepRoutine, this) == 0;
    }
    if (!started) {
        m_jobRegistry.CloseResults();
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
    m_jobRegistry.CloseResults();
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
    // 在途凭证覆盖结果交接及完成回调尾部；HTTP 发送由独立的拥有型正文继续保活。
    m_executor.Stop();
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
