
#include "ChildCallSession.h"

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

using execution_contract::ExecutionOutcome;
using execution_contract::ExecutionRequest;
using Clock = std::chrono::steady_clock;

class CallBatch final
{
public:
    enum class Retention
    {
        kFullResult,
        kConsumedSummary
    };
    using Results = std::variant<std::vector<ExecutionOutcome>, CallSummary>;

    static CallItemSummary Summarize(const ExecutionOutcome& outcome)
    {
        if (outcome.IsSucceeded()) {
            return std::get<ExecutionSuccess>(outcome.value).receipt;
        }
        const auto& failure = std::get<ExecutionFailure>(outcome.value);
        return CallFailure{
            failure.code, outcome.message, failure.diagnostics, failure.externalCode, outcome.ExecutionMayContinue()
        };
    }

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
            auto contents = std::move(success.result).TakeBytes(m_maxResultSize);
            if (auto* failure = std::get_if<storage::FileFailure>(&contents)) {
                return ExecutionOutcome::Failed(ExecutionCode::kExecutionFailed, failure->message);
            }
            return {
                ExecutionSuccess{
                    success.resultEncoding, std::get<std::string>(std::move(contents)), std::move(success.receipt)
                },
                std::move(result.message)
            };
        }
        void Consumed(std::size_t index, ExecutionOutcome result)
        {
            std::lock_guard<bthread::Mutex> lock(m_mutex);
            auto& slot = ReleaseConsumed(index);
            slot.retainedSize = result.IsSucceeded() ? std::get<ExecutionSuccess>(result.value).resultData.size() : 0;
            slot.memorySize = slot.retainedSize;
            m_resultSize += slot.retainedSize;
            m_memorySize += slot.memorySize;
            slot.value = std::move(result);
        }
        /** @brief 调用方已销毁完整正文；摘要不占结果字节额度。 */
        void Consumed(std::size_t index, CallItemSummary summary)
        {
            std::lock_guard<bthread::Mutex> lock(m_mutex);
            auto& slot = ReleaseConsumed(index);
            slot.value = std::move(summary);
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
        CallSummary FinishSummaries()
        {
            CallSummary result;
            result.reserve(m_slots.size());
            std::lock_guard<bthread::Mutex> lock(m_mutex);
            for (auto& slot : m_slots) {
                if (auto* summary = std::get_if<CallItemSummary>(&slot.value)) {
                    result.push_back(std::move(*summary));
                } else {
                    result.emplace_back(CallNotDispatched{});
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
            // 普通集合保留完整业务值；惰性消费结束后只保留摘要，两者不同时拥有正文。
            std::variant<Phase, TaskOutcome, ExecutionOutcome, CallItemSummary> value = Phase::kWaiting;
            std::size_t retainedSize = 0;  ///< 此槽位仍持有的完整结果容量，单位字节。
            std::size_t memorySize = 0;    ///< 此槽位当前持有的结果内存容量，单位字节。
            bool HasPhase(Phase expected) const
            {
                const auto* phase = std::get_if<Phase>(&value);
                return phase && *phase == expected;
            }
        };
        /** @brief 调用方持有结果锁；实际正文已销毁或即将交给完整结果槽。 */
        Slot& ReleaseConsumed(std::size_t index)
        {
            auto& slot = m_slots[index];
            if (!slot.HasPhase(Phase::kConsuming)) {
                throw std::logic_error("Call 结果没有消费权或已被重复消费");
            }
            m_resultSize -= slot.retainedSize;
            m_memorySize -= slot.memorySize;
            slot.retainedSize = 0;
            slot.memorySize = 0;
            return slot;
        }
        static TaskOutcome LocalOutcome(ExecutionOutcome result)
        {
            if (!result.IsSucceeded()) {
                return {std::get<ExecutionFailure>(std::move(result.value)), std::move(result.message)};
            }
            auto& success = std::get<ExecutionSuccess>(result.value);
            return {
                TaskSuccess{
                    success.resultEncoding, payload::Payload(std::move(success.resultData)), std::move(success.receipt)
                },
                std::move(result.message)
            };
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

    CallBatch(std::size_t count, std::size_t resultLimit, Retention retention)
        : m_replies(std::make_shared<Replies>(count, resultLimit))
        , m_cancellations(count)
        , m_retention(retention)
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
    void CancelPending() noexcept
    {
        for (auto& cancellation : m_cancellations) {
            auto cancel = std::exchange(cancellation, {});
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
            std::optional<CallItemSummary> summary;
            {
                auto outcome = m_replies->Materialize(item.index, std::move(item.outcome));
                if (m_retention == Retention::kConsumedSummary) {
                    // 消费者可移动整个结果；真实回执必须在交付业务之前保存。
                    summary.emplace(Summarize(outcome));
                }
                const bool current = consume(item.index, outcome) && outcome.IsSucceeded();
                accepted = accepted && current;
                if (!summary) {
                    m_replies->Consumed(item.index, std::move(outcome));
                }
            }
            if (summary) {
                // 完整正文及其字符串容量先在锁外销毁，再允许下一项接收使用该额度。
                m_replies->Consumed(item.index, std::move(*summary));
            }
        }
        return accepted;
    }
    void Abandon() { m_replies->Abandon(); }
    Results Finish()
    {
        if (m_retention == Retention::kConsumedSummary) {
            return m_replies->FinishSummaries();
        }
        return m_replies->Finish();
    }

private:
    // 取消闭包可能拥有客户端 Call，而 Call 回调拥有 Replies；父会话独占闭包避免形成拥有环。
    // 异步回复只保活结果及输入捕获，不能延长父会话的取消责任。
    std::shared_ptr<Replies> m_replies;
    std::vector<WorkflowCancellation> m_cancellations;
    const Retention m_retention;
    std::size_t m_submitted = 0;
    std::size_t m_observed = 0;
};

}  // namespace

struct ChildCallState : std::enable_shared_from_this<ChildCallState>
{
    /** @brief 整个集合的拥有输入预留；回调捕获也持有它，避免父退出提前归还额度。 */
    struct InputReservation
    {
        InputReservation(const std::shared_ptr<ChildCallState>& runtime, std::shared_ptr<ExecutionExitLease> lease)
            : drainLease(runtime->options.retainTail ? runtime->options.retainTail() : nullptr)
            , executionLease(std::move(lease))
            , owner(runtime)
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
            if (runtime->snapshot.stopping) {
                return false;
            }
            sharedLeases.push_back(std::move(lease));
            runtime->snapshot.inputSize += additional;
            size += additional;
            reserved = true;
            return true;
        }
        // 计数属于当前实例；回调不能通过调用端口反向形成 Impl 的拥有环。
        // 准确退出租约最后归还，零字节出站回调也延续父任务的真实排空。
        std::shared_ptr<RuntimeDrain::Lease> drainLease;
        std::shared_ptr<ExecutionExitLease> executionLease;
        std::weak_ptr<ChildCallState> owner;
        std::size_t size = 0;  ///< 本集合已取得且仍持有的输入预留总容量，单位字节。
        bool reserved = false;
        std::vector<std::shared_ptr<RuntimeAdmissionLease>> sharedLeases;
    };

    /** @brief 先销毁未派发输入，再释放预留；已派发输入的借用由回调捕获延续。 */
    struct InputBatch
    {
        std::shared_ptr<InputReservation> reservation;
        std::vector<WorkflowCall> invocations;
    };

    struct Session
    {
        Session(
            std::shared_ptr<ChildCallState> runtime, const PluginExecutionTask& input, PluginExecutionBudget limits,
            ChildCallHooks activity
        )
            : executionLease(limits.executionLease)
            , owner(std::move(runtime))
            , request(input)
            , budget(std::move(limits))
            , hooks(std::move(activity))
        {
        }
        bool StopRequested()
        {
            if (terminating || stopQueryFailed || Clock::now() >= budget.deadline ||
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

        void EnterCleanup()
        {
            const bool wasTerminating = terminating;
            terminating = true;
            if (!wasTerminating) {
                try {
                    hooks.suspend();
                } catch (const ExecutionInterrupted& terminal) {
                    childExecutionMayContinue = childExecutionMayContinue || terminal.executionMayContinue;
                } catch (...) {
                    // 原异常由外层保留；收尾仍必须接管同一个清理额度。
                }
            }
            // 释放响应不确定时，节点仍保守持有原许可直到明确释放或 Drained。
            // 终止后不再取得正常活动许可，清理通道不存在反向等待正常许可的路径。
            if (!*hooks.cleanup) {
                *hooks.cleanup = owner->options.cleanup->Acquire({});
            }
        }

        [[noreturn]] void Terminate()
        {
            ExecutionCode code = ExecutionCode::kUnavailable;
            if (stopQueryFailed) {
                code = ExecutionCode::kExecutionFailed;
            } else if (Clock::now() >= budget.deadline) {
                code = ExecutionCode::kTimeout;
            } else if (executionLease && executionLease->StopRequested()) {
                code = ExecutionCode::kCancelled;
            }
            EnterCleanup();
            throw ExecutionInterrupted{code, childExecutionMayContinue};
        }

        void EnterActivity(bool resume)
        {
            if (StopRequested()) {
                Terminate();
            }
            if (resume) {
                std::lock_guard<std::mutex> lock(owner->mutex);
                ++owner->snapshot.resumeQueued;
            }
            bool acquired = false;
            try {
                acquired = hooks.resume();
            } catch (...) {
                if (resume) {
                    std::lock_guard<std::mutex> lock(owner->mutex);
                    --owner->snapshot.resumeQueued;
                }
                throw;
            }
            if (resume) {
                std::lock_guard<std::mutex> lock(owner->mutex);
                --owner->snapshot.resumeQueued;
            }
            if (!acquired || StopRequested()) {
                Terminate();
            }
        }

        [[noreturn]] void TerminateCall(CallBatch& batch, ExecutionCode code, bool executionMayContinue)
        {
            const auto state = batch.CompletionState()->State();
            childExecutionMayContinue = childExecutionMayContinue || executionMayContinue ||
                                        state.executionMayContinue || state.completed < batch.Submitted();
            batch.CancelPending();
            batch.Abandon();
            EnterCleanup();
            // 已让出正常许可的内部异常不能交给作者的 std::exception 恢复路径继续业务。
            throw ExecutionInterrupted{code, childExecutionMayContinue};
        }

        CallBatch::Results Call(
            std::vector<WorkflowCall> invocations, CallOptions options, PluginExecutionContext::CallObserver consume,
            std::shared_ptr<InputReservation> preparedReservation = {},
            CallBatch::Retention retention = CallBatch::Retention::kFullResult
        )
        {
            if (StopRequested()) {
                Terminate();
            }
            const auto window = options.maxInFlight;
            const auto policy = options.failurePolicy;
            if (invocations.size() > owner->options.maxBatchCalls || window > owner->options.maxCallWindow) {
                throw std::invalid_argument("Call 集合数量或窗口超出会话限制");
            }
            std::size_t inputSize = 0;
            for (const auto& invocation : invocations) {
                if (invocation.inputData.size() > owner->options.maxCallInputSize - inputSize) {
                    throw std::invalid_argument("Call 集合持有的输入超过单次调用限制");
                }
                inputSize += invocation.inputData.size();
            }
            const bool alreadyReserved = static_cast<bool>(preparedReservation);
            InputBatch inputs{
                alreadyReserved ? std::move(preparedReservation)
                                : std::make_shared<InputReservation>(owner, executionLease),
                std::move(invocations)
            };
            if (!alreadyReserved && !inputs.reservation->Extend(inputSize)) {
                if (StopRequested()) {
                    Terminate();
                }
                std::vector<ExecutionOutcome> rejected;
                rejected.reserve(inputs.invocations.size());
                for (std::size_t index = 0; index < inputs.invocations.size(); ++index) {
                    rejected.push_back(ExecutionOutcome::Failed(ExecutionCode::kUnavailable, "工作流输入保留总额已满"));
                }
                if (retention == CallBatch::Retention::kConsumedSummary) {
                    CallSummary summaries;
                    summaries.reserve(rejected.size());
                    for (const auto& outcome : rejected) {
                        summaries.push_back(CallBatch::Summarize(outcome));
                    }
                    return summaries;
                }
                return rejected;
            }
            auto& calls = inputs.invocations;
            CallBatch batch(calls.size(), owner->options.maxBatchResultSize, retention);
            const auto completionState = batch.CompletionState();
            bool stopPending = false;
            try {
                while (batch.IsPending(stopPending)) {
                    hooks.suspend();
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
                        const auto limit = budget.deadline;
                        const auto remaining =
                            std::chrono::duration_cast<std::chrono::milliseconds>(limit - dispatchTime);
                        if (remaining.count() <= 0) {
                            completionState->Complete(
                                index, ExecutionOutcome::Failed(ExecutionCode::kTimeout, "子调用或父调用期限已过")
                            );
                            stopPending = policy == CallFailurePolicy::kStopPending;
                            continue;
                        }
                        if (!budget.binding) {
                            completionState->Complete(
                                index,
                                ExecutionOutcome::Rejected(ExecutionCode::kInvalidArgument, "子调用缺少父任务绑定")
                            );
                            continue;
                        }
                        const auto receiveCapacity = owner->options.maxBatchResultSize;
                        const auto callDeadline = budget.deadline;
                        try {
                            TaskStreamChildRequest child;
                            child.operation = invocation.target;
                            child.caller = {
                                budget.binding->taskId, budget.binding->pluginInstanceId, budget.binding->nodeInstanceId
                            };
                            child.controlInstanceId = budget.binding->controlInstanceId;
                            // 身份构造与派发共用失败边界，资源异常仍走集合原有的取消、等待与恢复流程。
                            child.request.requestId = GenerateUuidV4();
                            child.request.inputSize = invocation.inputData.size();
                            child.request.maxInputSize = std::max<std::size_t>(1, invocation.inputData.size());
                            // 目标操作尚未选择，固定结果上限由握手绑定，不能继承父结果上限。
                            child.request.maxResultSize = 0;
                            child.request.deadline = callDeadline;
                            TaskPayloadReceiverFactory receive =
                                [completionState, index, receiveCapacity, files = owner->options.files](
                                    PayloadEncoding, std::size_t bytes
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
                                return payload::PayloadReceiver::Begin(bytes, receiveCapacity, *files);
                            };
                            auto completeChild = [completionState, index,
                                                  inputReservation = inputs.reservation](TaskOutcome result) {
                                completionState->CompleteDelivered(index, std::move(result));
                            };
                            auto cancel = owner->options.invokeTask(
                                std::move(child), payload::Payload(std::move(invocation.inputData)), std::move(receive),
                                std::move(completeChild)
                            );
                            batch.RegisterCancellation(index, std::move(cancel));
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
                        constexpr bool kResumeWorkflow = true;
                        EnterActivity(kResumeWorkflow);
                    } catch (const ExecutionInterrupted& terminal) {
                        bool executionMayContinue = terminal.executionMayContinue;
                        const auto current = completionState->State();
                        executionMayContinue = executionMayContinue || current.completed < batch.Submitted() ||
                                               current.executionMayContinue;
                        // 恢复排队也属于集合等待边界；终止不能绕过未收敛子调用的取消责任。
                        batch.CancelPending();
                        batch.Abandon();
                        throw ExecutionInterrupted{terminal.code, executionMayContinue};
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
            } catch (const ExecutionInterrupted& terminal) {
                TerminateCall(batch, terminal.code, terminal.executionMayContinue);
            } catch (...) {
                TerminateCall(batch, ExecutionCode::kExecutionFailed, false);
            }
        }

        std::vector<CallItemSummary> CallLazy(
            std::size_t count, PluginExecutionContext::InputPreparer prepare, CallOptions options,
            PluginExecutionContext::CallObserver consume
        )
        {
            if (count > owner->options.maxBatchCalls || options.maxInFlight > owner->options.maxCallWindow) {
                throw std::invalid_argument("惰性Call数量或窗口超出会话限制");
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
                std::vector<WorkflowCall> inputs;
                std::vector<std::size_t> indices;
                auto reservation = std::make_shared<InputReservation>(owner, executionLease);
                const auto end = std::min(count, next + options.maxInFlight);
                for (; next < end; ++next) {
                    if (StopRequested()) {
                        Terminate();
                    }
                    auto prepared = [&]() -> CallResult<WorkflowCall> {
                        try {
                            return prepare(next);
                        } catch (const std::exception& error) {
                            return CallFailure{
                                ExecutionCode::kExecutionFailed, "输入准备异常：" + std::string(error.what()), {}
                            };
                        }
                    }();
                    if (auto* input = std::get_if<WorkflowCall>(&prepared)) {
                        const auto bytes = input->inputData.size();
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
                        continue;
                    }
                    inputs.push_back(std::get<WorkflowCall>(std::move(prepared)));
                    indices.push_back(next);
                }
                if (stopped) {
                    break;
                }
                const auto consumeWindowResult = [&](std::size_t index, ExecutionOutcome& outcome) {
                    const bool accepted = consume(indices[index], outcome);
                    stopped = stopped || (!accepted && options.failurePolicy == CallFailurePolicy::kStopPending);
                    return accepted;
                };
                auto outcomes = std::get<CallSummary>(Call(
                    std::move(inputs), options, consumeWindowResult, std::move(reservation),
                    CallBatch::Retention::kConsumedSummary
                ));
                for (std::size_t index = 0; index < outcomes.size(); ++index) {
                    stopped = stopped || (std::holds_alternative<CallFailure>(outcomes[index]) &&
                                          options.failurePolicy == CallFailurePolicy::kStopPending);
                    results[indices[index]] = std::move(outcomes[index]);
                }
            }
            return results;
        }

        std::unique_ptr<PluginExecutionContext> MakeContext()
        {
            auto callChildren = [this](
                                    std::vector<WorkflowCall> invocations, CallOptions options,
                                    PluginExecutionContext::CallObserver consume
                                ) {
                return std::get<std::vector<ExecutionOutcome>>(Call(std::move(invocations), options, std::move(consume))
                );
            };
            auto queryStop = [this] { return StopRequested(); };
            auto reportProgress = [this](WorkflowProgress progress) {
                if (StopRequested()) {
                    Terminate();
                }
                if (executionLease) {
                    executionLease->Progress({progress.stage, progress.completed, progress.total});
                }
                if (owner->options.progress) {
                    owner->options.progress(request.requestId, std::move(progress));
                }
            };
            auto callLazyChildren = [this](
                                        std::size_t count, PluginExecutionContext::InputPreparer prepare,
                                        CallOptions options, PluginExecutionContext::CallObserver consume
                                    ) { return CallLazy(count, std::move(prepare), options, std::move(consume)); };
            PluginExecutionContext::TaskIdentity identity;
            identity.rootTaskId = budget.binding ? budget.binding->rootTaskId : request.requestId;
            identity.taskId = budget.binding ? budget.binding->taskId : request.requestId;
            auto context = std::make_unique<PluginExecutionContext>(
                std::move(callChildren), std::move(queryStop), std::move(reportProgress), std::move(callLazyChildren),
                std::move(identity)
            );
            context->deadline = budget.deadline;
            context->maxResultSize = request.operation.maxResultBytes;
            context->allowedThreads = owner->options.allowedThreads;
            return context;
        }

        // 最后析构，覆盖请求和所有完成/停止捕获清理。
        std::shared_ptr<ExecutionExitLease> executionLease;
        std::shared_ptr<ChildCallState> owner;
        const PluginExecutionTask& request;
        PluginExecutionBudget budget;
        ChildCallHooks hooks;
        bool childExecutionMayContinue = false;
        bool stopQueryFailed = false;
        bool terminating = false;
        // 对应原会话析构入口的释放时机；业务完成回调返回后才归还活动或清理信用。
    };

    explicit ChildCallState(ChildCallOptions configuration)
        : options(std::move(configuration))
    {
    }
    void ReleaseInputs(std::size_t bytes)
    {
        std::lock_guard<std::mutex> lock(mutex);
        snapshot.inputSize -= bytes;
    }
    ChildCallOptions options;
    std::mutex mutex;
    struct Snapshot
    {
        bool stopping = false;
        std::size_t inputSize = 0;
        std::size_t waiting = 0;
        std::size_t resumeQueued = 0;
    } snapshot;
};

struct ChildCallSession::Impl
{
    std::shared_ptr<ChildCallState> state;
    std::unique_ptr<ChildCallState::Session> session;
};

ChildCallSession::ChildCallSession(
    const PluginExecutionTask& request, PluginExecutionBudget budget, ChildCallOptions options, ChildCallHooks hooks
)
    : m_impl(std::make_unique<Impl>())
{
    m_impl->state = std::make_shared<ChildCallState>(std::move(options));
    m_impl->session =
        std::make_unique<ChildCallState::Session>(m_impl->state, request, std::move(budget), std::move(hooks));
}
ChildCallSession::~ChildCallSession() = default;
std::unique_ptr<PluginExecutionContext> ChildCallSession::MakeContext()
{
    return m_impl->session->MakeContext();
}
bool ChildCallSession::ExecutionMayContinue() const noexcept
{
    return m_impl->session->childExecutionMayContinue;
}
}  // namespace dcp::plugin
