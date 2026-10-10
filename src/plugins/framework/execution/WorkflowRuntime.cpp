
#include "WorkflowRuntime.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <exception>
#include <limits>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <utility>
#include <vector>

#include <bthread/bthread.h>
#include <bthread/condition_variable.h>
#include <bthread/mutex.h>

#include "ExecutionTracker.h"
#include "infra/identity/Uuid.h"
#include "infra/log/Log.h"

namespace dcp::plugin {
using dcp::execution_contract::ExecutionFailure;
using dcp::execution_contract::ExecutionSuccess;
namespace {
using execution_contract::ExecutionCode;

using execution_contract::ChildInvocation;
using execution_contract::ExecutionCall;
using execution_contract::ExecutionOutcome;
using execution_contract::ExecutionRequest;
using Clock = std::chrono::steady_clock;

// 不继承 std::exception，避免通常的子调用错误处理吞掉根终止。只在 Runtime 边界捕获。
struct WorkflowTerminated
{
    ExecutionCode code;
    bool executionMayContinue;
};

void Deliver(ExecutorDone done, ExecutorOutcome result) noexcept
{
    try {
        done(std::move(result));
    } catch (const std::exception& error) {
        ERRLOG("工作流完成通知异常：%s", error.what());
    } catch (...) {
        ERRLOG("工作流完成通知发生未知异常");
    }
}

struct BatchCompletion
{
    enum class Admission
    {
        kReserved,
        kCapacity,
        kDuplicate
    };
    BatchCompletion(std::size_t count, std::size_t resultLimit)
        : results(count)
        , retainedBytes(count, 0)
        , claimed(count, false)
        , maxResultBytes(resultLimit)
    {
    }
    bthread::Mutex mutex;
    bthread::ConditionVariable condition;
    std::vector<std::optional<ExecutionOutcome>> results;
    std::vector<std::size_t> retainedBytes;
    std::vector<bool> claimed;
    std::size_t completed = 0;
    bool failed = false;
    bool executionMayContinue = false;
    std::size_t maxResultBytes;
    std::size_t resultBytes = 0;
    bool abandoned = false;

    Admission AdmitResult(std::size_t index, std::size_t bytes)
    {
        std::lock_guard<bthread::Mutex> lock(mutex);
        if (abandoned || claimed[index]) {
            return Admission::kDuplicate;
        }
        claimed[index] = true;
        if (bytes > maxResultBytes - resultBytes) {
            return Admission::kCapacity;
        }
        retainedBytes[index] = bytes;
        resultBytes += bytes;
        return Admission::kReserved;
    }
    void Complete(std::size_t index, ExecutionOutcome result, bool ownsAdmission = false)
    {
        std::lock_guard<bthread::Mutex> lock(mutex);
        if (!abandoned && !results[index] && (ownsAdmission || !claimed[index])) {
            claimed[index] = true;
            resultBytes -= retainedBytes[index];
            retainedBytes[index] = 0;
            if (result.IsSucceeded()) {
                if (std::get<ExecutionSuccess>(result.value).result.ByteSize() > maxResultBytes - resultBytes) {
                    result = ExecutionOutcome::Failed(ExecutionCode::kUnavailable, "Call 集合结果保留容量已满");
                } else {
                    retainedBytes[index] = std::get<ExecutionSuccess>(result.value).result.ByteSize();
                    resultBytes += retainedBytes[index];
                }
            }
            failed = failed || !result.IsSucceeded();
            executionMayContinue = executionMayContinue || result.ExecutionMayContinue();
            results[index] = std::move(result);
            ++completed;
            condition.notify_all();
        }
    }
    void Abandon()
    {
        decltype(results) removed;
        {
            std::lock_guard<bthread::Mutex> lock(mutex);
            abandoned = true;
            removed.swap(results);
            results.resize(claimed.size());
            resultBytes = 0;
        }
    }
    void Consumed(std::size_t index)
    {
        std::lock_guard<bthread::Mutex> lock(mutex);
        const auto& result = results[index];
        if (!result) {
            throw std::logic_error("尚未完成的Call结果不能消费");
        }
        resultBytes -= retainedBytes[index];
        retainedBytes[index] = 0;
        if (const auto* success = std::get_if<ExecutionSuccess>(&result->value)) {
            retainedBytes[index] = success->result.ByteSize();
        }
        resultBytes += retainedBytes[index];
    }
};

}  // namespace

struct WorkflowRuntime::Impl : std::enable_shared_from_this<Impl>
{
    /** @brief 整个集合的拥有输入预留；回调捕获也持有它，避免父退出提前归还额度。 */
    struct InputReservation
    {
        InputReservation(
            const std::shared_ptr<Impl>& runtime, std::size_t inputBytes, std::shared_ptr<ExecutionExitLease> lease
        )
            : executionLease(std::move(lease))
            , owner(runtime)
            , bytes(inputBytes)
        {
        }
        ~InputReservation()
        {
            if (reserved) {
                if (const auto runtime = owner.lock()) {
                    runtime->ReleaseInputs(bytes);
                }
            }
        }
        bool TryReserve()
        {
            const auto initial = std::exchange(bytes, 0);
            return Extend(initial);
        }
        bool Extend(std::size_t additional)
        {
            const auto runtime = owner.lock();
            if (!runtime) {
                return false;
            }
            auto lease = runtime->options.admission->AcquireInputs(additional);
            if (!lease) {
                return false;
            }
            std::lock_guard<std::mutex> lock(runtime->mutex);
            if (runtime->snapshot.stopping ||
                additional > runtime->options.maxRetainedInputBytes - runtime->snapshot.inputBytes) {
                return false;
            }
            sharedLeases.push_back(std::move(lease));
            runtime->snapshot.inputBytes += additional;
            bytes += additional;
            reserved = true;
            return true;
        }
        // 计数属于当前实例；回调不能通过调用端口反向形成 Impl 的拥有环。
        // 准确退出租约最后归还，零字节出站回调也延续父scope的真实排空。
        std::shared_ptr<ExecutionExitLease> executionLease;
        std::weak_ptr<Impl> owner;
        std::size_t bytes;
        bool reserved = false;
        std::vector<std::shared_ptr<RuntimeAdmissionLease>> sharedLeases;
    };

    /** @brief 先销毁未派发输入，再释放预留；已派发输入的借用由回调捕获延续。 */
    struct InputBatch
    {
        std::shared_ptr<InputReservation> reservation;
        std::vector<ExecutionCall> invocations;
    };

    struct Session
    {
        Session(
            std::shared_ptr<Impl> runtime, ExecutionRequest input, PluginExecutionBudget limits, ExecutorDone done,
            std::shared_ptr<RuntimeAdmissionLease> admitted
        )
            : executionLease(limits.executionLease)
            , preparedInputLease(limits.preparedInputLease)
            , admissionLease(std::move(admitted))
            , owner(std::move(runtime))
            , request(std::move(input))
            , budget(std::move(limits))
            , completion(std::move(done))
        {
        }
        ~Session()
        {
            if (hasActivity) {
                owner->activity->Leave();
            }
            if (hasCleanup) {
                owner->cleanup.Leave();
            }
        }

        bool StopRequested()
        {
            if (stopQueryFailed || Clock::now() >= budget.deadline ||
                owner->options.shutdown->Deadline() != Clock::time_point::max()) {
                return true;
            }
            try {
                return budget.stopRequested && budget.stopRequested();
            } catch (...) {
                // 将停止查询故障转为黏性的根终止事实，不能让异常越过已释放 activity 的等待边界。
                stopQueryFailed = true;
                return true;
            }
        }

        [[noreturn]] void Terminate()
        {
            if (hasActivity) {
                owner->activity->Leave();
                hasActivity = false;
            }
            // 根终止只进入独立的有界清理通道。非协作子 Compute 持有正常 activity 时也能展开父栈。
            if (!hasCleanup) {
                hasCleanup = owner->cleanup.Enter({});
            }
            ExecutionCode code = ExecutionCode::kUnavailable;
            if (stopQueryFailed) {
                code = ExecutionCode::kExecutionFailed;
            } else if (Clock::now() >= budget.deadline) {
                code = ExecutionCode::kTimeout;
            } else if (executionLease && executionLease->StopRequested()) {
                code = ExecutionCode::kCancelled;
            }
            throw WorkflowTerminated{code, childExecutionMayContinue};
        }

        void EnterActivity(bool resume)
        {
            if (resume) {
                std::lock_guard<std::mutex> lock(owner->mutex);
                ++owner->snapshot.resumeQueued;
            }
            hasActivity = owner->activity->Enter([this] { return StopRequested(); });
            if (resume) {
                std::lock_guard<std::mutex> lock(owner->mutex);
                --owner->snapshot.resumeQueued;
            }
            if (!hasActivity || StopRequested()) {
                Terminate();
            }
        }

        void Cancel(std::vector<WorkflowCancellation>& cancellations)
        {
            for (auto& cancel : cancellations) {
                if (cancel) {
                    auto once = std::exchange(cancel, {});
                    try {
                        once();
                    } catch (...) {
                        ERRLOG("子调用取消入口异常，继续收敛其余调用");
                    }
                }
            }
        }

        std::vector<ExecutionOutcome> Call(
            std::vector<ExecutionCall> invocations, CallOptions options, WorkflowContext::CallObserver consume,
            std::shared_ptr<InputReservation> preparedReservation = {}
        )
        {
            if (StopRequested()) {
                Terminate();
            }
            const auto window = options.maxInFlight;
            const auto policy = options.failurePolicy;
            if (invocations.size() > owner->options.maxBatchCalls || window == 0 ||
                window > owner->options.maxCallWindow ||
                (policy != CallFailurePolicy::kCollectAll && policy != CallFailurePolicy::kStopPending)) {
                throw std::invalid_argument("Call 集合数量、窗口或失败策略超出会话限制");
            }
            std::size_t inputBytes = 0;
            for (const auto& invocation : invocations) {
                if (invocation.request.input.ByteSize() > owner->options.maxCallInputBytes - inputBytes) {
                    throw std::invalid_argument("Call 集合持有的输入超过单次调用限制");
                }
                inputBytes += invocation.request.input.ByteSize();
            }
            const bool alreadyReserved = static_cast<bool>(preparedReservation);
            InputBatch inputs{
                alreadyReserved ? std::move(preparedReservation)
                                : std::make_shared<InputReservation>(owner, inputBytes, executionLease),
                std::move(invocations)
            };
            if (!alreadyReserved && !inputs.reservation->TryReserve()) {
                if (StopRequested()) {
                    Terminate();
                }
                std::vector<ExecutionOutcome> rejected;
                rejected.reserve(inputs.invocations.size());
                for (std::size_t index = 0; index < inputs.invocations.size(); ++index) {
                    rejected.push_back(ExecutionOutcome::Failed(ExecutionCode::kUnavailable, "工作流输入保留总额已满"));
                }
                return rejected;
            }
            auto& calls = inputs.invocations;
            auto batch = std::make_shared<BatchCompletion>(calls.size(), owner->options.maxBatchResultBytes);
            std::vector<WorkflowCancellation> cancellations(calls.size());
            std::vector<bool> consumed(calls.size(), false);
            std::size_t submitted = 0;
            std::size_t observed = 0;
            bool stopPending = false;
            while (observed < submitted || (!stopPending && submitted < calls.size())) {
                owner->activity->Leave();
                hasActivity = false;
                {
                    std::lock_guard<std::mutex> lock(owner->mutex);
                    ++owner->snapshot.waiting;
                }
                while (!stopPending && submitted < calls.size() && submitted - observed < window) {
                    if (StopRequested()) {
                        break;
                    }
                    auto invocation = std::move(calls[submitted]);
                    const auto index = submitted++;
                    const auto remaining =
                        std::chrono::duration_cast<std::chrono::milliseconds>(budget.deadline - Clock::now());
                    if (remaining.count() <= 0) {
                        batch->Complete(index, ExecutionOutcome::Failed(ExecutionCode::kTimeout, "父调用期限已过"));
                        break;
                    }
                    invocation.remainingTimeoutMs =
                        std::min(invocation.remainingTimeoutMs, static_cast<std::uint64_t>(remaining.count()));
                    invocation.maxResultBytes = std::min(invocation.maxResultBytes, budget.maxResultBytes);
                    if (!budget.binding) {
                        batch->Complete(
                            index, ExecutionOutcome::Rejected(ExecutionCode::kInvalidArgument, "子调用缺少父任务绑定")
                        );
                        continue;
                    }
                    invocation.request.requestId = GenerateUuidV4();
                    ChildInvocation child{
                        std::move(invocation.target),
                        std::move(invocation.request),
                        invocation.remainingTimeoutMs,
                        invocation.maxResultBytes,
                        budget.binding->taskId,
                        budget.binding->nodeInstanceId,
                        {},
                        {},
                        {}
                    };
                    const auto maxResultBytes = invocation.maxResultBytes;
                    const auto callDeadline = std::min(
                        budget.deadline, Clock::now() + std::chrono::milliseconds(invocation.remainingTimeoutMs)
                    );
                    try {
                        cancellations[index] = owner->invoke(
                            std::move(child),
                            [batch, index, maxResultBytes, prepareResult = owner->options.materializeResult,
                             parentTaskId =
                                 budget.binding ? std::optional<std::string>(budget.binding->taskId) : std::nullopt,
                             parentDeadline = callDeadline,
                             inputReservation = inputs.reservation](ExecutionOutcome result) {
                                if (result.IsSucceeded() &&
                                    std::get<ExecutionSuccess>(result.value).result.ByteSize() > maxResultBytes) {
                                    result = ExecutionOutcome::Failed(
                                        ExecutionCode::kExecutionFailed, "子调用结果超过请求预算"
                                    );
                                }
                                const auto admitted = batch->AdmitResult(
                                    index, result.IsSucceeded()
                                               ? std::get<ExecutionSuccess>(result.value).result.ByteSize()
                                               : 0
                                );
                                if (admitted == BatchCompletion::Admission::kDuplicate) {
                                    return;
                                }
                                if (admitted == BatchCompletion::Admission::kCapacity) {
                                    result = ExecutionOutcome::Failed(
                                        ExecutionCode::kUnavailable, "Call结果真实字节容量已满"
                                    );
                                } else if (result.IsSucceeded() && prepareResult && parentTaskId) {
                                    try {
                                        result = prepareResult(std::move(result), *parentTaskId, parentDeadline);
                                    } catch (const std::exception& error) {
                                        result = ExecutionOutcome::Failed(
                                            ExecutionCode::kExecutionFailed,
                                            "子结果直取异常：" + std::string(error.what())
                                        );
                                    } catch (...) {
                                        result = ExecutionOutcome::Failed(
                                            ExecutionCode::kExecutionFailed, "子结果直取发生未知异常"
                                        );
                                    }
                                }
                                batch->Complete(index, std::move(result), true);
                            }
                        );
                    } catch (const std::exception& error) {
                        batch->Complete(
                            index, ExecutionOutcome::Failed(
                                       ExecutionCode::kInternal, "无法发起子调用：" + std::string(error.what())
                                   )
                        );
                    } catch (...) {
                        batch->Complete(index, ExecutionOutcome::Failed(ExecutionCode::kInternal, "无法发起子调用"));
                    }
                    std::lock_guard<bthread::Mutex> lock(batch->mutex);
                    stopPending = policy == CallFailurePolicy::kStopPending && batch->failed;
                }
                if (stopPending) {
                    Cancel(cancellations);
                }
                while (!StopRequested()) {
                    std::unique_lock<bthread::Mutex> lock(batch->mutex);
                    if (batch->completed != observed || observed >= submitted) {
                        break;
                    }
                    batch->condition.wait_for(lock, 10000);
                }
                {
                    std::lock_guard<bthread::Mutex> lock(batch->mutex);
                    observed = batch->completed;
                    stopPending = stopPending || (policy == CallFailurePolicy::kStopPending && batch->failed);
                    childExecutionMayContinue = childExecutionMayContinue || batch->executionMayContinue;
                }
                {
                    std::lock_guard<std::mutex> lock(owner->mutex);
                    --owner->snapshot.waiting;
                }
                if (StopRequested()) {
                    childExecutionMayContinue = childExecutionMayContinue || observed < submitted;
                    Cancel(cancellations);
                    batch->Abandon();
                    Terminate();
                }
                if (stopPending) {
                    Cancel(cancellations);
                }
                try {
                    EnterActivity(true);
                } catch (const WorkflowTerminated& terminal) {
                    bool executionMayContinue = terminal.executionMayContinue;
                    {
                        std::lock_guard<bthread::Mutex> lock(batch->mutex);
                        executionMayContinue =
                            executionMayContinue || batch->completed < submitted || batch->executionMayContinue;
                    }
                    // 恢复排队也属于集合等待边界；终止不能绕过未收敛子调用的取消责任。
                    Cancel(cancellations);
                    batch->Abandon();
                    throw WorkflowTerminated{terminal.code, executionMayContinue};
                }
                if (consume) {
                    std::vector<std::size_t> ready;
                    {
                        std::lock_guard<bthread::Mutex> lock(batch->mutex);
                        for (std::size_t index = 0; index < submitted; ++index) {
                            if (!consumed[index] && batch->results[index]) {
                                consumed[index] = true;
                                ready.push_back(index);
                            }
                        }
                    }
                    try {
                        for (const auto index : ready) {
                            if (StopRequested()) {
                                Cancel(cancellations);
                                Terminate();
                            }
                            // 每个结果只写入一次，消费由父线程串行进行；不在 batch 锁内调用业务 codec。
                            auto& result = batch->results[index];
                            const bool accepted =
                                result && (!consume || consume(index, *result)) && result->IsSucceeded();
                            if (!accepted && policy == CallFailurePolicy::kStopPending) {
                                stopPending = true;
                            }
                            batch->Consumed(index);
                        }
                    } catch (...) {
                        Cancel(cancellations);
                        batch->Abandon();
                        throw;
                    }
                    if (stopPending) {
                        Cancel(cancellations);
                    }
                }
            }
            std::vector<ExecutionOutcome> results;
            results.reserve(calls.size());
            std::lock_guard<bthread::Mutex> lock(batch->mutex);
            for (auto& result : batch->results) {
                if (result) {
                    results.push_back(std::move(*result));
                } else {
                    results.push_back(ExecutionOutcome::Failed(ExecutionCode::kNotDispatched, "前序子调用失败，未派发")
                    );
                }
            }
            return results;
        }

        std::vector<CallItemSummary> CallLazy(
            std::size_t count, WorkflowContext::InputPreparer prepare, CallOptions options,
            WorkflowContext::CallObserver consume
        )
        {
            if (count > owner->options.maxBatchCalls || options.maxInFlight == 0 ||
                options.maxInFlight > owner->options.maxCallWindow || !prepare || !consume) {
                throw std::invalid_argument("惰性Call数量、窗口或回调无效");
            }
            std::vector<CallItemSummary> results;
            results.reserve(count);
            for (std::size_t index = 0; index < count; ++index) {
                results.emplace_back(CallNotDispatched{});
            }
            std::size_t next = 0;
            bool stopped = false;
            while (next < count && !stopped) {
                if (StopRequested()) {
                    Terminate();
                }
                std::vector<ExecutionCall> inputs;
                std::vector<std::size_t> indices;
                auto reservation = std::make_shared<InputReservation>(owner, 0, executionLease);
                const auto end = std::min(count, next + options.maxInFlight);
                for (; next < end; ++next) {
                    if (StopRequested()) {
                        Terminate();
                    }
                    auto prepared = [&]() -> CallResult<ExecutionCall> {
                        try {
                            return prepare(next);
                        } catch (const std::exception& error) {
                            return CallFailure{
                                ExecutionCode::kExecutionFailed, "输入准备异常：" + std::string(error.what()), {}
                            };
                        }
                    }();
                    if (auto* invocation = std::get_if<ExecutionCall>(&prepared)) {
                        const auto bytes = invocation->request.input.ByteSize();
                        if (bytes > owner->options.maxCallInputBytes - reservation->bytes ||
                            !reservation->Extend(bytes)) {
                            prepared = CallFailure{ExecutionCode::kUnavailable, "惰性Call当前窗口输入容量已满", {}};
                        }
                    }
                    if (auto* failure = std::get_if<CallFailure>(&prepared)) {
                        results[next] = std::move(*failure);
                        stopped = options.failurePolicy == CallFailurePolicy::kStopPending;
                        if (stopped) {
                            break;
                        }
                    } else {
                        inputs.push_back(std::get<ExecutionCall>(std::move(prepared)));
                        indices.push_back(next);
                    }
                }
                if (stopped) {
                    break;
                }
                auto outcomes = Call(
                    std::move(inputs), options,
                    [&](std::size_t index, ExecutionOutcome& outcome) {
                        const bool accepted = consume(indices[index], outcome);
                        stopped = stopped || (!accepted && options.failurePolicy == CallFailurePolicy::kStopPending);
                        return accepted;
                    },
                    std::move(reservation)
                );
                for (std::size_t index = 0; index < outcomes.size(); ++index) {
                    stopped = stopped || (!outcomes[index].IsSucceeded() &&
                                          options.failurePolicy == CallFailurePolicy::kStopPending);
                    // 惰性消费已转交业务字节，摘要只保留回执或失败，不能伪造空载荷成功结果。
                    if (outcomes[index].IsSucceeded()) {
                        results[indices[index]] = std::get<ExecutionSuccess>(outcomes[index].value).receipt;
                    } else if (outcomes[index].Code() != ExecutionCode::kNotDispatched) {
                        const auto& failure = std::get<ExecutionFailure>(outcomes[index].value);
                        results[indices[index]] = CallFailure{
                            failure.code, outcomes[index].message, failure.diagnostics, failure.externalCode,
                            outcomes[index].ExecutionMayContinue()
                        };
                    }
                }
            }
            return results;
        }

        void Run()
        {
            auto result = ExecutorOutcome::Failed(ExecutionCode::kInternal, "工作流尚未执行");
            try {
                EnterActivity(false);
                WorkflowContext context(
                    [this](
                        std::vector<ExecutionCall> invocations, CallOptions options,
                        WorkflowContext::CallObserver consume
                    ) { return Call(std::move(invocations), options, std::move(consume)); },
                    [this] { return StopRequested(); },
                    [this](WorkflowProgress progress) {
                        if (StopRequested()) {
                            Terminate();
                        }
                        if (executionLease) {
                            executionLease->Progress({progress.stage, progress.completed, progress.total});
                        }
                        if (owner->options.progress) {
                            owner->options.progress(request.requestId, std::move(progress));
                        }
                    },
                    [this](
                        std::size_t count, WorkflowContext::InputPreparer prepare, CallOptions options,
                        WorkflowContext::CallObserver consume
                    ) { return CallLazy(count, std::move(prepare), options, std::move(consume)); },
                    budget.maxResultBytes, budget.binding ? budget.binding->rootTaskId : request.requestId,
                    budget.binding ? budget.binding->taskId : request.requestId
                );
                result = owner->executor->ExecuteWorkflow(request, context);
                if (auto* failure = std::get_if<ExecutionFailure>(&result.value);
                    failure && childExecutionMayContinue) {
                    failure->fact = execution_contract::ExecutionFact::kMayContinue;
                }
                if (StopRequested()) {
                    Terminate();
                }
                if (result.IsSucceeded() &&
                    std::get<ExecutorSuccess>(result.value).result.bytes.size() > budget.maxResultBytes) {
                    result = ExecutorOutcome::Failed(ExecutionCode::kExecutionFailed, "工作流结果超过大小限制");
                }
            } catch (const WorkflowTerminated& terminal) {
                result = ExecutorOutcome::Failed(
                    terminal.code, "工作流在受控边界终止", {}, std::nullopt, terminal.executionMayContinue
                );
            } catch (const std::exception& error) {
                result = ExecutorOutcome::Failed(
                    ExecutionCode::kExecutionFailed, "工作流异常：" + std::string(error.what())
                );
            } catch (...) {
                result = ExecutorOutcome::Failed(ExecutionCode::kExecutionFailed, "工作流发生未知异常");
            }
            if (executionLease) {
                executionLease->Returned();
            }
            Deliver(std::move(completion), std::move(result));
        }

        // 最后析构，覆盖请求和所有完成/停止捕获清理。
        std::shared_ptr<ExecutionExitLease> executionLease;
        std::shared_ptr<RuntimeAdmissionLease> preparedInputLease;
        std::shared_ptr<RuntimeAdmissionLease> admissionLease;
        std::shared_ptr<Impl> owner;
        ExecutionRequest request;
        PluginExecutionBudget budget;
        ExecutorDone completion;
        bool hasActivity = false;
        bool hasCleanup = false;
        bool childExecutionMayContinue = false;
        bool stopQueryFailed = false;
    };

    Impl(
        std::unique_ptr<PluginWorkflowExecutor> handler, WorkflowInvokePort port, std::shared_ptr<RuntimeActivity> gate,
        WorkflowRuntimeOptions limits
    )
        : executor(std::move(handler))
        , invoke(std::move(port))
        , activity(std::move(gate))
        , options(std::move(limits))
        , cleanup(1)
    {
        if (!executor || !invoke || !activity || !options.shutdown || options.maxLiveSessions == 0 ||
            options.maxInputBytes == 0 || options.maxRetainedInputBytes == 0 || options.maxCallInputBytes == 0 ||
            options.maxResultBytes == 0 || options.maxBatchCalls == 0 || options.maxCallWindow == 0 ||
            options.maxBatchResultBytes == 0 || options.shutdownTimeout.count() <= 0) {
            throw std::invalid_argument("工作流执行器、调用端口与容量必须有效");
        }
        if (!options.admission) {
            options.admission =
                std::make_shared<RuntimeAdmission>(options.maxLiveSessions, options.maxRetainedInputBytes);
        }
    }

    void CalculateAsync(ExecutionRequest request, PluginExecutionBudget budget, ExecutorDone done)
    {
        if (!done) {
            throw std::invalid_argument("工作流完成函数不得为空");
        }
        if (!request.input.IsInline() || request.input.ByteSize() > options.maxInputBytes ||
            budget.maxResultBytes == 0) {
            Deliver(
                std::move(done),
                ExecutorOutcome::Failed(ExecutionCode::kInvalidArgument, "工作流输入、结果预算或作用域类别非法")
            );
            return;
        }
        budget.maxResultBytes = std::min(budget.maxResultBytes, options.maxResultBytes);
        auto admissionLease =
            options.admission->AcquireSession(budget.preparedInputLease ? 0 : request.input.ByteSize());
        if (!admissionLease) {
            Deliver(
                std::move(done),
                ExecutorOutcome::Failed(ExecutionCode::kUnavailable, "插件实例共享准入容量已满或已关闭")
            );
            return;
        }
        auto session = std::make_unique<Session>(
            shared_from_this(), std::move(request), std::move(budget), std::move(done), std::move(admissionLease)
        );
        bool accepted = false;
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (!snapshot.stopping && snapshot.liveSessions < options.maxLiveSessions &&
                session->request.input.ByteSize() <= options.maxRetainedInputBytes - snapshot.inputBytes) {
                ++snapshot.liveSessions;
                snapshot.inputBytes += session->request.input.ByteSize();
                accepted = true;
            }
        }
        if (!accepted) {
            Deliver(
                std::move(session->completion),
                ExecutorOutcome::Failed(ExecutionCode::kUnavailable, "工作流会话容量已满或正在停止")
            );
            return;
        }
        bthread_t task;
        const int started = bthread_start_background(
            &task, nullptr,
            [](void* argument) -> void* {
                auto current = std::unique_ptr<Session>(static_cast<Session*>(argument));
                const auto owner = current->owner;
                const auto bytes = current->request.input.ByteSize();
                current->Run();
                current.reset();
                owner->ReleaseSession(bytes);
                return nullptr;
            },
            session.get()
        );
        if (started != 0) {
            const auto bytes = session->request.input.ByteSize();
            Deliver(
                std::move(session->completion),
                ExecutorOutcome::Failed(ExecutionCode::kInternal, "无法启动工作流 bthread")
            );
            session.reset();
            ReleaseSession(bytes);
        } else {
            // bthread 可已执行并释放对象；此处只转移所有权，不再解引用。
            static_cast<void>(session.release());
        }
    }

    void ReleaseSession(std::size_t bytes)
    {
        std::lock_guard<std::mutex> lock(mutex);
        --snapshot.liveSessions;
        snapshot.inputBytes -= bytes;
        condition.notify_all();
    }

    void ReleaseInputs(std::size_t bytes)
    {
        std::lock_guard<std::mutex> lock(mutex);
        snapshot.inputBytes -= bytes;
        condition.notify_all();
    }

    std::unique_ptr<PluginWorkflowExecutor> executor;
    WorkflowInvokePort invoke;
    std::shared_ptr<RuntimeActivity> activity;
    WorkflowRuntimeOptions options;
    RuntimeActivity cleanup;
    mutable std::mutex mutex;
    std::condition_variable condition;
    WorkflowRuntimeSnapshot snapshot;
};

WorkflowRuntime::WorkflowRuntime(
    std::unique_ptr<PluginWorkflowExecutor> executor, WorkflowInvokePort invoke,
    std::shared_ptr<RuntimeActivity> activity, WorkflowRuntimeOptions options
)
    : m_impl(std::make_shared<Impl>(std::move(executor), std::move(invoke), std::move(activity), std::move(options)))
{
}

WorkflowRuntime::~WorkflowRuntime()
{
    RequestStop();
    WaitStopped();
}

void WorkflowRuntime::CalculateAsync(ExecutionRequest request, PluginExecutionBudget budget, ExecutorDone done)
{
    m_impl->CalculateAsync(std::move(request), std::move(budget), std::move(done));
}

void WorkflowRuntime::RequestStop()
{
    m_impl->options.admission->Close();
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    m_impl->snapshot.stopping = true;
    m_impl->options.shutdown->Request(m_impl->options.shutdownTimeout);
    m_impl->condition.notify_all();
}

bool WorkflowRuntime::WaitStopped()
{
    std::unique_lock<std::mutex> lock(m_impl->mutex);
    if (!m_impl->snapshot.stopping) {
        return false;
    }
    return m_impl->condition.wait_until(lock, m_impl->options.shutdown->Deadline(), [this] {
        return m_impl->snapshot.liveSessions == 0 && m_impl->snapshot.inputBytes == 0;
    });
}

WorkflowRuntimeSnapshot WorkflowRuntime::Snapshot() const
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    return m_impl->snapshot;
}

}  // namespace dcp::plugin
