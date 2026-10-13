
#include "WorkflowRuntime.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <exception>
#include <limits>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <bthread/bthread.h>
#include <bthread/condition_variable.h>
#include <bthread/mutex.h>

#include "ExecutionTracker.h"
#include "ExecutorResultPolicy.h"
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

class CallBatch final
{
public:
    struct Snapshot
    {
        std::size_t completed;
        bool failed;
        bool executionMayContinue;
    };
    class Replies final
    {
    public:
        enum class Admission
        {
            kReserved,
            kCapacity,
            kDuplicate
        };
        struct ReadyResult
        {
            std::size_t index;
            TaskOutcome outcome;
        };
        Replies(std::size_t count, std::size_t resultLimit)
            : m_slots(count)
            , m_maxResultSize(resultLimit)
        {
        }
        Admission AdmitResult(std::size_t index, std::size_t bytes)
        {
            std::lock_guard<bthread::Mutex> lock(m_mutex);
            if (m_abandoned || !m_slots[index].HasPhase(Phase::kWaiting)) {
                return Admission::kDuplicate;
            }
            auto& slot = m_slots[index];
            slot.value = Phase::kReceiving;
            if (bytes > m_maxResultSize - m_resultSize) {
                return Admission::kCapacity;
            }
            slot.retainedSize = bytes;
            m_resultSize += bytes;
            return Admission::kReserved;
        }
        void Complete(std::size_t index, ExecutionOutcome result)
        {
            CompleteResult(index, LocalOutcome(std::move(result)), CompletionPath::kUnclaimed);
        }
        void CompleteClaimed(std::size_t index, ExecutionOutcome result)
        {
            CompleteResult(index, LocalOutcome(std::move(result)), CompletionPath::kClaimed);
        }
        void CompleteClaimed(std::size_t index, TaskOutcome result)
        {
            CompleteResult(index, std::move(result), CompletionPath::kClaimed);
        }
        void CompleteDelivered(std::size_t index, TaskOutcome result)
        {
            CompleteResult(index, std::move(result), CompletionPath::kDelivery);
        }
        Snapshot State() const
        {
            std::lock_guard<bthread::Mutex> lock(m_mutex);
            return {m_completed, m_failed, m_executionMayContinue};
        }
        bool WaitForChange(std::size_t observed, std::size_t submitted)
        {
            std::unique_lock<bthread::Mutex> lock(m_mutex);
            if (m_completed == observed && observed < submitted) {
                m_condition.wait_for(lock, 10000);
            }
            return m_completed != observed || observed >= submitted;
        }
        std::vector<ReadyResult> TakeReady(std::size_t submitted)
        {
            std::vector<ReadyResult> ready;
            ready.reserve(submitted);
            std::lock_guard<bthread::Mutex> lock(m_mutex);
            for (std::size_t index = 0; index < submitted; ++index) {
                auto& slot = m_slots[index];
                if (auto* result = std::get_if<TaskOutcome>(&slot.value)) {
                    ready.push_back({index, std::move(*result)});
                    slot.value = Phase::kConsuming;
                }
            }
            return ready;
        }
        /** @brief 仅在父 activity 内调用；文件正文先取得内存额度，再在结果锁外读取。 */
        ExecutionOutcome Materialize(std::size_t index, TaskOutcome result)
        {
            if (!result.IsSucceeded()) {
                return {std::get<ExecutionFailure>(std::move(result.value)), std::move(result.message)};
            }
            auto& success = std::get<TaskSuccess>(result.value);
            const auto bytes = success.result.ByteSize();
            if (!success.result.IsMemory()) {
                std::lock_guard<bthread::Mutex> lock(m_mutex);
                auto& slot = m_slots[index];
                if (!slot.HasPhase(Phase::kConsuming) || bytes > m_maxResultSize - m_memorySize) {
                    return ExecutionOutcome::Failed(ExecutionCode::kUnavailable, "子结果文件读取的内存额度不足");
                }
                // 文件占本地缓存额度；完整内存副本在读取前独立记账，不重复计算逻辑结果长度。
                slot.memorySize = bytes;
                m_memorySize += bytes;
            }
            auto schema = success.resultEncoding;
            auto contents = std::move(success.result).TakeBytes(m_maxResultSize);
            if (auto* failure = std::get_if<storage::FileFailure>(&contents)) {
                return ExecutionOutcome::Failed(ExecutionCode::kExecutionFailed, failure->message);
            }
            return ExecutionOutcome::Succeeded(
                std::move(schema), std::get<std::string>(std::move(contents)), std::move(result.message),
                std::move(success.receipt)
            );
        }
        void Consumed(std::size_t index, ExecutionOutcome result)
        {
            std::lock_guard<bthread::Mutex> lock(m_mutex);
            auto& slot = m_slots[index];
            if (!slot.HasPhase(Phase::kConsuming)) {
                throw std::logic_error("Call 结果没有消费权或已被重复消费");
            }
            m_resultSize -= slot.retainedSize;
            m_memorySize -= slot.memorySize;
            slot.retainedSize = result.IsSucceeded() ? std::get<ExecutionSuccess>(result.value).resultData.size() : 0;
            slot.memorySize = slot.retainedSize;
            m_resultSize += slot.retainedSize;
            m_memorySize += slot.memorySize;
            slot.value = std::move(result);
        }
        std::vector<ExecutionOutcome> Finish()
        {
            std::vector<ExecutionOutcome> result;
            result.reserve(m_slots.size());
            std::lock_guard<bthread::Mutex> lock(m_mutex);
            for (auto& slot : m_slots) {
                if (auto* consumed = std::get_if<ExecutionOutcome>(&slot.value)) {
                    result.push_back(std::move(*consumed));
                } else {
                    result.push_back(ExecutionOutcome::Failed(ExecutionCode::kNotDispatched, "前序子调用失败，未派发"));
                }
            }
            return result;
        }
        void Abandon()
        {
            decltype(m_slots) removed;
            {
                std::lock_guard<bthread::Mutex> lock(m_mutex);
                m_abandoned = true;
                removed.swap(m_slots);
                m_resultSize = 0;
                m_memorySize = 0;
            }
        }

    private:
        enum class Phase
        {
            kWaiting,
            kReceiving,
            kConsuming
        };
        enum class CompletionPath
        {
            kUnclaimed,
            kClaimed,
            kDelivery
        };
        struct Slot
        {
            // TaskOutcome 就绪时拥有本地正文；ExecutionOutcome 表示父 activity 已消费的业务值。
            std::variant<Phase, TaskOutcome, ExecutionOutcome> value = Phase::kWaiting;
            std::size_t retainedSize = 0;  ///< 此槽位仍持有的完整结果容量，单位字节。
            std::size_t memorySize = 0;    ///< 此槽位当前持有的结果内存容量，单位字节。
            bool HasPhase(Phase expected) const
            {
                const auto* phase = std::get_if<Phase>(&value);
                return phase && *phase == expected;
            }
        };
        static TaskOutcome LocalOutcome(ExecutionOutcome result)
        {
            if (!result.IsSucceeded()) {
                return {std::get<ExecutionFailure>(std::move(result.value)), std::move(result.message)};
            }
            auto& success = std::get<ExecutionSuccess>(result.value);
            auto schema = success.resultEncoding;
            return TaskOutcome::Succeeded(
                std::move(schema), payload::Payload(std::move(success.resultData)), std::move(result.message),
                std::move(success.receipt)
            );
        }
        void CompleteResult(std::size_t index, TaskOutcome result, CompletionPath path)
        {
            std::lock_guard<bthread::Mutex> lock(m_mutex);
            if (m_abandoned) {
                return;
            }
            auto& slot = m_slots[index];
            const bool waiting = slot.HasPhase(Phase::kWaiting);
            const bool receiving = slot.HasPhase(Phase::kReceiving);
            if ((!waiting && !receiving) || (path == CompletionPath::kUnclaimed && !waiting) ||
                (path == CompletionPath::kClaimed && !receiving)) {
                return;
            }
            if (path == CompletionPath::kDelivery && waiting && result.IsSucceeded()) {
                result = TaskOutcome::Failed(ExecutionCode::kInternal, "子结果未经过接收前槽位预留");
            }
            m_resultSize -= slot.retainedSize;
            m_memorySize -= slot.memorySize;
            slot.retainedSize = 0;
            slot.memorySize = 0;
            if (result.IsSucceeded()) {
                const auto& payload = std::get<TaskSuccess>(result.value).result;
                const auto bytes = payload.ByteSize();
                if (bytes > m_maxResultSize - m_resultSize) {
                    result = TaskOutcome::Failed(ExecutionCode::kUnavailable, "Call 集合结果保留容量已满");
                } else {
                    slot.retainedSize = bytes;
                    m_resultSize += bytes;
                    if (payload.IsMemory()) {
                        slot.memorySize = bytes;
                        m_memorySize += bytes;
                    }
                }
            }
            m_failed = m_failed || !result.IsSucceeded();
            m_executionMayContinue = m_executionMayContinue || result.ExecutionMayContinue();
            slot.value = std::move(result);
            ++m_completed;
            m_condition.notify_all();
        }
        mutable bthread::Mutex m_mutex;
        bthread::ConditionVariable m_condition;
        std::vector<Slot> m_slots;
        const std::size_t m_maxResultSize;  ///< 本集合结果总容量上限，单位字节。
        std::size_t m_resultSize = 0;       ///< 仍持有的结果总容量，单位字节。
        std::size_t m_memorySize = 0;       ///< 仍持有的结果内存容量，单位字节。
        std::size_t m_completed = 0;
        bool m_failed = false;
        bool m_executionMayContinue = false;
        bool m_abandoned = false;
    };

    CallBatch(std::size_t count, std::size_t resultLimit)
        : m_replies(std::make_shared<Replies>(count, resultLimit))
        , m_cancellations(count)
    {
    }
    const std::shared_ptr<Replies>& CompletionState() const { return m_replies; }
    bool IsPending(bool stopPending) const
    {
        return m_observed < m_submitted || (!stopPending && m_submitted < m_cancellations.size());
    }
    bool CanSubmit(std::size_t window) const
    {
        return m_submitted < m_cancellations.size() && m_submitted - m_observed < window;
    }
    std::size_t Submit() { return m_submitted++; }
    std::size_t Submitted() const { return m_submitted; }
    Snapshot Observe()
    {
        const auto state = m_replies->State();
        m_observed = state.completed;
        return state;
    }
    bool WaitForChange() { return m_replies->WaitForChange(m_observed, m_submitted); }
    void RegisterCancellation(std::size_t index, WorkflowCancellation cancel)
    {
        m_cancellations[index] = std::move(cancel);
    }
    void CancelPending() const noexcept
    {
        for (const auto& cancel : m_cancellations) {
            if (cancel) {
                try {
                    cancel();
                } catch (...) {
                    WARNLOG("子调用取消端口异常，仍继续展开工作流栈");
                }
            }
        }
    }
    template <typename TObserver>
    bool ConsumeReady(TObserver&& consume)
    {
        auto ready = m_replies->TakeReady(m_submitted);
        bool accepted = true;
        for (auto& item : ready) {
            auto outcome = m_replies->Materialize(item.index, std::move(item.outcome));
            const bool current = consume(item.index, outcome) && outcome.IsSucceeded();
            accepted = accepted && current;
            m_replies->Consumed(item.index, std::move(outcome));
        }
        return accepted;
    }
    void Abandon() { m_replies->Abandon(); }
    std::vector<ExecutionOutcome> Finish() { return m_replies->Finish(); }

private:
    // 取消闭包可能拥有客户端 Call，而 Call 回调拥有 Replies；父会话独占闭包避免形成拥有环。
    // 异步回复只保活结果及输入捕获，不能延长父会话的取消责任。
    std::shared_ptr<Replies> m_replies;
    std::vector<WorkflowCancellation> m_cancellations;
    std::size_t m_submitted = 0;
    std::size_t m_observed = 0;
};

}  // namespace

struct WorkflowRuntime::Impl : std::enable_shared_from_this<Impl>
{
    /** @brief 整个集合的拥有输入预留；回调捕获也持有它，避免父退出提前归还额度。 */
    struct InputReservation
    {
        InputReservation(
            const std::shared_ptr<Impl>& runtime, std::size_t inputSize, std::shared_ptr<ExecutionExitLease> lease
        )
            : executionLease(std::move(lease))
            , owner(runtime)
            , size(inputSize)
        {
        }
        ~InputReservation()
        {
            if (reserved) {
                if (const auto runtime = owner.lock()) {
                    runtime->ReleaseInputs(size);
                }
            }
        }
        bool TryReserve()
        {
            const auto initial = std::exchange(size, 0);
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
                additional > runtime->options.maxRetainedInputSize - runtime->snapshot.inputSize) {
                return false;
            }
            sharedLeases.push_back(std::move(lease));
            runtime->snapshot.inputSize += additional;
            size += additional;
            reserved = true;
            return true;
        }
        // 计数属于当前实例；回调不能通过调用端口反向形成 Impl 的拥有环。
        // 准确退出租约最后归还，零字节出站回调也延续父scope的真实排空。
        std::shared_ptr<ExecutionExitLease> executionLease;
        std::weak_ptr<Impl> owner;
        std::size_t size;  ///< 本集合仍持有的输入预留总容量，单位字节。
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
            std::shared_ptr<Impl> runtime, TaskRequest input, PluginExecutionBudget limits, ExecutorDone done,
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

        std::vector<ExecutionOutcome> Call(
            std::vector<ExecutionCall> invocations, CallOptions options, WorkflowContext::CallObserver consume,
            std::shared_ptr<InputReservation> preparedReservation = {},
            std::vector<std::optional<Clock::time_point>> preparedDeadlines = {}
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
            if (!preparedDeadlines.empty() && preparedDeadlines.size() != invocations.size()) {
                throw std::invalid_argument("惰性输入期限与调用数量不一致");
            }
            std::size_t inputSize = 0;
            for (const auto& invocation : invocations) {
                if (invocation.request.inputData.size() > owner->options.maxCallInputSize - inputSize) {
                    throw std::invalid_argument("Call 集合持有的输入超过单次调用限制");
                }
                inputSize += invocation.request.inputData.size();
            }
            const bool alreadyReserved = static_cast<bool>(preparedReservation);
            InputBatch inputs{
                alreadyReserved ? std::move(preparedReservation)
                                : std::make_shared<InputReservation>(owner, inputSize, executionLease),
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
            CallBatch batch(calls.size(), owner->options.maxBatchResultSize);
            const auto completionState = batch.CompletionState();
            bool stopPending = false;
            while (batch.IsPending(stopPending)) {
                owner->activity->Leave();
                hasActivity = false;
                {
                    std::lock_guard<std::mutex> lock(owner->mutex);
                    ++owner->snapshot.waiting;
                }
                while (!stopPending && batch.CanSubmit(window)) {
                    if (StopRequested()) {
                        break;
                    }
                    auto invocation = std::move(calls[batch.Submitted()]);
                    const auto index = batch.Submit();
                    const auto dispatchTime = Clock::now();
                    auto limit = budget.deadline;
                    if (!preparedDeadlines.empty() && preparedDeadlines[index]) {
                        limit = std::min(limit, *preparedDeadlines[index]);
                    }
                    const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(limit - dispatchTime);
                    if (remaining.count() <= 0) {
                        completionState->Complete(
                            index, ExecutionOutcome::Failed(ExecutionCode::kTimeout, "子调用或父调用期限已过")
                        );
                        stopPending = policy == CallFailurePolicy::kStopPending;
                        continue;
                    }
                    invocation.remainingTimeout =
                        std::min(invocation.remainingTimeout, static_cast<std::uint64_t>(remaining.count()));
                    invocation.maxResultSize = std::min(invocation.maxResultSize, budget.maxResultSize);
                    if (!budget.binding) {
                        completionState->Complete(
                            index, ExecutionOutcome::Rejected(ExecutionCode::kInvalidArgument, "子调用缺少父任务绑定")
                        );
                        continue;
                    }
                    invocation.request.requestId = GenerateUuidV4();
                    ChildInvocation child{
                        std::move(invocation.target),
                        std::move(invocation.request),
                        invocation.remainingTimeout,
                        invocation.maxResultSize,
                        budget.binding->taskId,
                        budget.binding->nodeInstanceId,
                        {},
                        {},
                        {}
                    };
                    const auto maxResultSize = invocation.maxResultSize;
                    const auto callDeadline = dispatchTime + std::chrono::milliseconds(invocation.remainingTimeout);
                    try {
                        if (owner->options.invokeTask) {
                            execution_contract::ChildCallMetadata metadata{
                                {execution_contract::MakePluginSelection(child), child.request.requestId,
                                 child.request.inputData.size(), child.remainingTimeout, child.maxResultSize,
                                 child.request.inputEncoding},
                                budget.binding->taskId,
                                budget.binding->nodeInstanceId,
                                budget.binding->pluginInstanceId,
                                budget.binding->pluginInstanceId,
                                budget.binding->controlInstanceId
                            };
                            TaskPayloadReceiverFactory receive =
                                [completionState, index, maxResultSize, files = owner->options.files](
                                    PayloadEncoding, std::size_t bytes, std::string_view digest
                                ) -> std::variant<payload::PayloadReceiver, storage::FileFailure> {
                                const auto admitted = completionState->AdmitResult(index, bytes);
                                if (admitted == CallBatch::Replies::Admission::kDuplicate) {
                                    return storage::FileFailure{
                                        storage::FileCode::kDuplicate, "结果槽已完成或父集合已关闭"
                                    };
                                }
                                if (admitted == CallBatch::Replies::Admission::kCapacity) {
                                    completionState->CompleteClaimed(
                                        index,
                                        TaskOutcome::Failed(ExecutionCode::kUnavailable, "Call 结果真实字节容量已满")
                                    );
                                    return storage::FileFailure{storage::FileCode::kCapacity, "结果槽容量不足"};
                                }
                                return payload::PayloadReceiver::Begin(bytes, maxResultSize, *files, std::move(digest));
                            };
                            auto cancel = owner->options.invokeTask(
                                std::move(metadata), payload::Payload(std::move(child.request.inputData)), callDeadline,
                                std::move(receive),
                                [completionState, index, inputReservation = inputs.reservation](TaskOutcome result) {
                                    completionState->CompleteDelivered(index, std::move(result));
                                }
                            );
                            batch.RegisterCancellation(index, std::move(cancel));
                        } else {
                            auto cancel = owner->invoke(
                                std::move(child),
                                [completionState, index, maxResultSize,
                                 prepareResult = owner->options.materializeResult,
                                 parentTaskId =
                                     budget.binding ? std::optional<std::string>(budget.binding->taskId) : std::nullopt,
                                 parentDeadline = callDeadline,
                                 inputReservation = inputs.reservation](ExecutionOutcome result) {
                                    if (result.IsSucceeded() &&
                                        std::get<ExecutionSuccess>(result.value).resultData.size() > maxResultSize) {
                                        result = ExecutionOutcome::Failed(
                                            ExecutionCode::kExecutionFailed, "子调用结果超过请求预算"
                                        );
                                    }
                                    const auto admitted = completionState->AdmitResult(
                                        index, result.IsSucceeded()
                                                   ? std::get<ExecutionSuccess>(result.value).resultData.size()
                                                   : 0
                                    );
                                    if (admitted == CallBatch::Replies::Admission::kDuplicate) {
                                        return;
                                    }
                                    if (admitted == CallBatch::Replies::Admission::kCapacity) {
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
                                    completionState->CompleteClaimed(index, std::move(result));
                                }
                            );
                            batch.RegisterCancellation(index, std::move(cancel));
                        }
                    } catch (const std::exception& error) {
                        completionState->Complete(
                            index, ExecutionOutcome::Failed(
                                       ExecutionCode::kInternal, "无法发起子调用：" + std::string(error.what())
                                   )
                        );
                    } catch (...) {
                        completionState->Complete(
                            index, ExecutionOutcome::Failed(ExecutionCode::kInternal, "无法发起子调用")
                        );
                    }
                    stopPending = policy == CallFailurePolicy::kStopPending && completionState->State().failed;
                }
                if (stopPending) {
                    batch.CancelPending();
                }
                while (!StopRequested() && !batch.WaitForChange()) {
                }
                const auto state = batch.Observe();
                stopPending = stopPending || (policy == CallFailurePolicy::kStopPending && state.failed);
                childExecutionMayContinue = childExecutionMayContinue || state.executionMayContinue;
                {
                    std::lock_guard<std::mutex> lock(owner->mutex);
                    --owner->snapshot.waiting;
                }
                if (StopRequested()) {
                    childExecutionMayContinue = childExecutionMayContinue || state.completed < batch.Submitted();
                    batch.CancelPending();
                    batch.Abandon();
                    Terminate();
                }
                if (stopPending) {
                    batch.CancelPending();
                }
                try {
                    EnterActivity(true);
                } catch (const WorkflowTerminated& terminal) {
                    bool executionMayContinue = terminal.executionMayContinue;
                    const auto current = completionState->State();
                    executionMayContinue =
                        executionMayContinue || current.completed < batch.Submitted() || current.executionMayContinue;
                    // 恢复排队也属于集合等待边界；终止不能绕过未收敛子调用的取消责任。
                    batch.CancelPending();
                    batch.Abandon();
                    throw WorkflowTerminated{terminal.code, executionMayContinue};
                }
                {
                    try {
                        const bool accepted = batch.ConsumeReady([&](std::size_t index, ExecutionOutcome& result) {
                            if (StopRequested()) {
                                batch.CancelPending();
                                Terminate();
                            }
                            return !consume || consume(index, result);
                        });
                        stopPending = stopPending || (!accepted && policy == CallFailurePolicy::kStopPending);
                    } catch (...) {
                        batch.CancelPending();
                        batch.Abandon();
                        throw;
                    }
                    if (stopPending) {
                        batch.CancelPending();
                    }
                }
            }
            return batch.Finish();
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
                std::vector<std::optional<Clock::time_point>> deadlines;
                auto reservation = std::make_shared<InputReservation>(owner, 0, executionLease);
                const auto end = std::min(count, next + options.maxInFlight);
                for (; next < end; ++next) {
                    if (StopRequested()) {
                        Terminate();
                    }
                    auto prepared = [&]() -> CallResult<WorkflowContext::PreparedInvocation> {
                        try {
                            return prepare(next);
                        } catch (const std::exception& error) {
                            return CallFailure{
                                ExecutionCode::kExecutionFailed, "输入准备异常：" + std::string(error.what()), {}
                            };
                        }
                    }();
                    const auto preparedAt = Clock::now();
                    if (auto* input = std::get_if<WorkflowContext::PreparedInvocation>(&prepared)) {
                        const auto bytes = input->invocation.request.inputData.size();
                        if (bytes > owner->options.maxCallInputSize - reservation->size ||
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
                        auto input = std::get<WorkflowContext::PreparedInvocation>(std::move(prepared));
                        std::optional<Clock::time_point> deadline;
                        if (input.remainingTimeout) {
                            const auto parentRemaining =
                                std::chrono::duration_cast<std::chrono::milliseconds>(budget.deadline - preparedAt);
                            if (parentRemaining.count() <= 0) {
                                deadline = budget.deadline;
                            } else {
                                // 先由父期限限幅，再转有符号时长，避免外部uint64期限的转换/相加溢出。
                                const auto duration = std::min(
                                    *input.remainingTimeout, static_cast<std::uint64_t>(parentRemaining.count())
                                );
                                deadline = preparedAt + std::chrono::milliseconds(duration);
                            }
                        }
                        inputs.push_back(std::move(input.invocation));
                        indices.push_back(next);
                        deadlines.push_back(deadline);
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
                    std::move(reservation), std::move(deadlines)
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

        ExecutorOutcome ExecuteWorkflow()
        {
            EnterActivity(false);
            // 先取得活动槽和副本预算，再读取文件；副本比预算租约先析构。
            std::shared_ptr<InputReservation> memoryReservation;
            if (!request.input.IsMemory()) {
                memoryReservation = std::make_shared<InputReservation>(owner, request.input.ByteSize(), executionLease);
                if (!memoryReservation->TryReserve()) {
                    return ExecutorOutcome::Failed(ExecutionCode::kUnavailable, "文件输入转为工作流字节的容量不足");
                }
            }
            const auto schema = request.inputEncoding;
            auto input = std::move(request.input).TakeBytes(owner->options.maxInputSize);
            if (const auto* failure = std::get_if<storage::FileFailure>(&input)) {
                return ExecutorOutcome::Failed(
                    ExecutionCode::kExecutionFailed, "读取工作流输入失败：" + failure->message
                );
            }
            if (StopRequested()) {
                Terminate();
            }
            ExecutionRequest algorithmRequest{
                request.requestId, request.operation, schema, std::get<std::string>(std::move(input))
            };
            WorkflowContext context(
                [this](
                    std::vector<ExecutionCall> invocations, CallOptions options, WorkflowContext::CallObserver consume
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
                budget.maxResultSize, budget.binding ? budget.binding->rootTaskId : request.requestId,
                budget.binding ? budget.binding->taskId : request.requestId
            );
            return owner->executor->ExecuteWorkflow(algorithmRequest, context);
        }

        void Run()
        {
            auto result = ExecutorOutcome::Failed(ExecutionCode::kInternal, "工作流尚未执行");
            try {
                result = ExecuteWorkflow();
                if (auto* failure = std::get_if<ExecutionFailure>(&result.value);
                    failure && childExecutionMayContinue) {
                    failure->fact = execution_contract::ExecutionFact::kMayContinue;
                }
                if (StopRequested()) {
                    Terminate();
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
            result = BoundCandidateResult(std::move(result), budget.maxResultSize);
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
        TaskRequest request;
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
        if (!executor || (!invoke && !options.invokeTask) || (options.invokeTask && !options.files) || !activity ||
            !options.shutdown || options.maxLiveSessions == 0 || options.maxInputSize == 0 ||
            options.maxRetainedInputSize == 0 || options.maxCallInputSize == 0 || options.maxResultSize == 0 ||
            options.maxBatchCalls == 0 || options.maxCallWindow == 0 || options.maxBatchResultSize == 0 ||
            options.shutdownTimeout.count() <= 0) {
            throw std::invalid_argument("工作流执行器、调用端口与容量必须有效");
        }
        if (!options.admission) {
            options.admission =
                std::make_shared<RuntimeAdmission>(options.maxLiveSessions, options.maxRetainedInputSize);
        }
    }

    void CalculateTaskAsync(TaskRequest request, PluginExecutionBudget budget, ExecutorDone done)
    {
        if (!done) {
            throw std::invalid_argument("工作流完成函数不得为空");
        }
        if (request.input.ByteSize() > options.maxInputSize || budget.maxResultSize == 0) {
            Deliver(
                std::move(done),
                ExecutorOutcome::Failed(ExecutionCode::kInvalidArgument, "工作流输入、结果预算或作用域类别非法")
            );
            return;
        }
        budget.maxResultSize = std::min(budget.maxResultSize, options.maxResultSize);
        auto admissionLease =
            budget.preparedSessionLease
                ? budget.preparedSessionLease
                : options.admission->AcquireSession(budget.preparedInputLease ? 0 : request.input.ByteSize());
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
                session->request.input.ByteSize() <= options.maxRetainedInputSize - snapshot.inputSize) {
                ++snapshot.liveSessions;
                snapshot.inputSize += session->request.input.ByteSize();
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
        snapshot.inputSize -= bytes;
        condition.notify_all();
    }

    void ReleaseInputs(std::size_t bytes)
    {
        std::lock_guard<std::mutex> lock(mutex);
        snapshot.inputSize -= bytes;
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
    auto schema = request.inputEncoding;
    TaskRequest task{
        std::move(request.requestId), std::move(request.operation), std::move(schema),
        payload::Payload(std::move(request.inputData))
    };
    CalculateTaskAsync(std::move(task), std::move(budget), std::move(done));
}

void WorkflowRuntime::CalculateTaskAsync(TaskRequest request, PluginExecutionBudget budget, ExecutorDone done)
{
    m_impl->CalculateTaskAsync(std::move(request), std::move(budget), std::move(done));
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
        return m_impl->snapshot.liveSessions == 0 && m_impl->snapshot.inputSize == 0;
    });
}

WorkflowRuntimeSnapshot WorkflowRuntime::Snapshot() const
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    return m_impl->snapshot;
}
bool WorkflowRuntime::SharesState(
    const RuntimeAdmission& admission, const RuntimeActivity& activity, const PluginShutdown& shutdown
) const noexcept
{
    return m_impl->options.admission.get() == &admission && m_impl->activity.get() == &activity &&
           m_impl->options.shutdown.get() == &shutdown;
}
bool WorkflowRuntime::Supports(const PluginDefinition& definition, const PluginCapabilities& capabilities) const
{
    if (capabilities.maxLiveSessions > m_impl->options.maxLiveSessions) {
        return false;
    }
    for (const auto& capability : capabilities.enabledOperations) {
        const auto* operation = FindPluginOperation(definition.operations, capability.operation);
        if (operation && operation->kind == PluginOperationKind::kWorkflow &&
            (capability.maxInputSize > m_impl->options.maxInputSize ||
             capability.maxResultSize > m_impl->options.maxResultSize)) {
            return false;
        }
    }
    return true;
}

}  // namespace dcp::plugin
