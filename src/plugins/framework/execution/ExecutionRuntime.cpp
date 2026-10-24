/** @file ExecutionRuntime.cpp
 * @brief Plugin 有界排队、算法执行与完成通知。
 */

#include "ExecutionRuntime.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <exception>
#include <limits>
#include <list>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <thread>
#include <utility>

#include "ExecutionTracker.h"
#include "ExecutorResultPolicy.h"
#include "RuntimeDrain.h"
#include "infra/log/Log.h"

namespace dcp::plugin {
using dcp::execution_contract::ExecutionFailure;

namespace {
using execution_contract::ExecutionCode;

using Clock = std::chrono::steady_clock;

/** @brief 完成权已转移，通知异常不能触发第二次交付。 */
void Deliver(ExecutorDone done, ExecutorOutcome result) noexcept
{
    try {
        done(std::move(result));
    } catch (const std::exception& error) {
        ERRLOG("Runtime 完成通知异常：%s", error.what());
    } catch (...) {
        ERRLOG("Runtime 完成通知发生未知异常");
    }
}

ExecutorOutcome CallExpired(bool executionMayContinue)
{
    return ExecutorOutcome::Failed(ExecutionCode::kTimeout, "调用期限已过", {}, std::nullopt, executionMayContinue);
}

}  // namespace

struct ExecutionRuntime::Impl : std::enable_shared_from_this<Impl>
{
    /** @brief 单次执行状态；所有可变状态由 Runtime 的 mutex 保护，不拥有线程或锁。
     * 完成权可先于算法返回交付；running 仍持有对象，直到执行和回调尾部全部退出。
     */
    class Run
    {
    public:
        enum class DeadlineState
        {
            kAvailable,
            kCallExpired,
            kWatchdogExpired
        };
        Run(PluginExecutionTask request, PluginExecutionBudget budget, ExecutorDone done,
            std::shared_ptr<RuntimeAdmissionLease> admissionLease, RuntimeDrain::Lease drainLease)
            : m_drainLease(std::move(drainLease))
            , m_executionLease(budget.executionLease)
            , m_admissionLease(std::move(admissionLease))
            , m_request(std::move(request))
            , m_inputSize(m_request.input.ByteSize())
            , m_done(std::move(done))
            , m_budget(std::move(budget))
        {
        }
        const PluginExecutionTask& Request() const { return m_request; }
        std::variant<std::string, storage::FileFailure> TakeInput(std::size_t maxBytes)
        {
            return std::move(m_request.input).TakeBytes(maxBytes);
        }
        payload::Payload& Input() { return m_request.input; }
        std::mutex& InputMutex() { return m_inputMutex; }
        std::size_t InputSize() const { return m_inputSize; }
        std::shared_ptr<RuntimeAdmissionLease> TakeInputAdmission()
        {
            return m_admissionLease->SplitInputs(m_inputSize);
        }
        void Prefetch(const std::shared_ptr<memory::MemoryBudget>& memoryBudget)
        {
            std::lock_guard<std::mutex> lock(m_inputMutex);
            static_cast<void>(m_request.input.MakeHot(memoryBudget));
        }
        const PluginExecutionBudget& Budget() const { return m_budget; }
        bool HasCompletion() const { return bool(m_done) && !m_callbackPending; }
        bool HasNotification() const { return m_notification.has_value(); }
        bool IsDrained() const { return m_executionReturned && !m_callbackPending; }
        bool IsExecuting() const { return m_executing; }
        bool IsTimedOut() const { return m_timedOut; }
        bool ChildMayContinue() const { return m_childMayContinue; }
        void ObserveChildContinuation(bool mayContinue) { m_childMayContinue = m_childMayContinue || mayContinue; }
        enum class ActivityState
        {
            kQueued,
            kActive,
            kSuspended,
            kResuming,
        };
        bool IsSuspended() const { return m_activityState == ActivityState::kSuspended; }
        bool IsResuming() const { return m_activityState == ActivityState::kResuming; }
        bool HasActivity() const { return bool(m_activityLease); }
        void MarkSuspended() { m_activityState = ActivityState::kSuspended; }
        void MarkResuming() { m_activityState = ActivityState::kResuming; }
        const std::shared_ptr<RuntimeActivity::Lease>& Cleanup() const { return m_cleanup; }
        void RetainActivity(RuntimeActivity::Lease lease)
        {
            m_activityLease = std::move(lease);
            m_activityState = ActivityState::kActive;
        }
        RuntimeActivity::Lease TakeActivity() { return std::move(m_activityLease); }
        Clock::time_point WatchdogDeadline() const { return m_watchdogDeadline; }
        void BeginExecution(Clock::time_point now, std::chrono::milliseconds timeout)
        {
            m_executing = true;
            if (timeout.count() > 0) {
                m_watchdogDeadline = now + timeout;
            }
        }
        DeadlineState EvaluateDeadline(Clock::time_point now) const
        {
            if (m_executing && now >= m_watchdogDeadline) {
                return DeadlineState::kWatchdogExpired;
            }
            if (now >= m_budget.deadline) {
                return DeadlineState::kCallExpired;
            }
            return DeadlineState::kAvailable;
        }
        ExecutorDone TakeCompletion()
        {
            if (m_done) {
                m_callbackPending = true;
            }
            return std::exchange(m_done, {});
        }
        void ScheduleNotification(ExecutorOutcome result)
        {
            if (HasCompletion()) {
                m_notification = std::move(result);
                m_callbackPending = true;
            }
        }
        ExecutorOutcome TakeNotification()
        {
            // 调用者持有 Impl::mutex，并已确认 HasNotification；期间不会撤销或覆盖通知。
            // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
            auto result = std::move(*m_notification);
            m_notification.reset();
            return result;
        }
        void MarkCompletionReturned() { m_callbackPending = false; }
        void MarkTimedOut() { m_timedOut = m_timedOut || m_executing; }
        void MarkExecutionReturned()
        {
            m_executing = false;
            m_executionReturned = true;
        }

    private:
        // 成员逆序析构：输入与捕获先退出，最终报告返回后才释放排空租约。
        RuntimeDrain::Lease m_drainLease;
        // 请求、预算和完成捕获先析构，最后归还本地计算或终止清理额度。
        RuntimeActivity::Lease m_activityLease;
        std::shared_ptr<RuntimeActivity::Lease> m_cleanup = std::make_shared<RuntimeActivity::Lease>();
        std::shared_ptr<ExecutionExitLease> m_executionLease;
        // 预算、完成捕获及请求先释放，再归还实例准入额度；执行退出租约仍保留到最终报告。
        std::shared_ptr<RuntimeAdmissionLease> m_admissionLease;
        PluginExecutionTask m_request;
        const std::size_t m_inputSize;
        std::mutex m_inputMutex;
        ExecutorDone m_done;
        PluginExecutionBudget m_budget;
        Clock::time_point m_watchdogDeadline = Clock::time_point::max();
        bool m_executing = false;
        bool m_timedOut = false;
        bool m_executionReturned = false;
        bool m_callbackPending = false;
        ActivityState m_activityState = ActivityState::kQueued;
        bool m_childMayContinue = false;
        std::optional<ExecutorOutcome> m_notification;
    };

    Impl(std::shared_ptr<Plugin> runtimeExecutor, ExecutionRuntimeOptions runtimeOptions)
        : executor(std::move(runtimeExecutor))
        , options(std::move(runtimeOptions))
    {
        constexpr auto kMaxTimeoutMs = std::numeric_limits<int>::max();
        if (!options.configuration || !executor || options.configuration->execution.maxActiveExecutions == 0 ||
            options.configuration->execution.allowedThreads == 0 || !options.admission ||
            (options.configuration->execution.maxQueuedTasks != 0 &&
             options.configuration->execution.maxQueuedInputBytes == 0)) {
            throw std::invalid_argument("Runtime 的执行器、执行槽、线程和字节预算必须有效");
        }
        if (options.configuration->execution.executionTimeout.count() < 0 ||
            options.configuration->execution.executionTimeout.count() > kMaxTimeoutMs ||
            options.configuration->execution.shutdownTimeout.count() <= 0 ||
            options.configuration->execution.shutdownTimeout.count() > kMaxTimeoutMs || !options.shutdown) {
            throw std::invalid_argument("Runtime 的看门狗或停止期限超出支持范围，或缺少停止通知对象");
        }
        if (!options.activity) {
            options.activity = std::make_shared<RuntimeActivity>(options.configuration->execution.maxActiveExecutions);
        }
        if (options.activity->Capacity() != options.configuration->execution.maxActiveExecutions) {
            throw std::invalid_argument("本地活动容量必须与冻结后的 max_running 一致");
        }
        options.children.admission = options.admission;
        options.children.configuration =
            std::shared_ptr<const PluginExecutionConfig>(options.configuration, &options.configuration->execution);
        options.children.shutdown = options.shutdown;
        options.children.retainTail = [this] { return std::make_shared<RuntimeDrain::Lease>(drain.Acquire()); };
        if (!options.children.cleanup) {
            options.children.cleanup = std::make_shared<RuntimeActivity>(1);
        }
        childOptions = std::make_shared<const ChildCallOptions>(std::move(options.children));
    }

    ~Impl()
    {
        // 停止期限届满后，请求仍持有 Impl；最后一个后台线程负责安全释放线程句柄。
        auto releaseThread = [](std::thread& thread) {
            if (!thread.joinable()) {
                return;
            }
            if (thread.get_id() == std::this_thread::get_id()) {
                thread.detach();
            } else {
                thread.join();
            }
        };
        releaseThread(monitor);
        for (auto& thread : notificationWorkers) {
            releaseThread(thread);
        }
    }

    void StartMonitor()
    {
        options.activity->SetReleased([weak = weak_from_this()] {
            if (auto runtime = weak.lock()) {
                std::lock_guard<std::mutex> lock(runtime->mutex);
                runtime->condition.notify_all();
            }
        });
        // 即使禁用算法看门狗，调用期限仍须覆盖排队和不支持协作停止的外部算法。
        try {
            // 通知并发固定为两个，排队和运行请求仍覆盖其回调尾部，通知积压不会无界接纳。
            for (auto& thread : notificationWorkers) {
                thread = std::thread([self = shared_from_this()] { self->RunNotifications(); });
            }
            monitor = std::thread([self = shared_from_this()] { self->Monitor(); });
        } catch (...) {
            std::lock_guard<std::mutex> lock(mutex);
            state = ExecutionRuntimeState::kStopping;
            condition.notify_all();
            throw;
        }
    }

    void CalculateTaskAsync(PluginExecutionTask request, PluginExecutionBudget budget, ExecutorDone done)
    {
        std::shared_ptr<Run> run;
        try {
            if (request.input.ByteSize() > request.operation.maxInputBytes) {
                {
                    std::lock_guard<std::mutex> lock(mutex);
                    ++rejectedInputs;
                    recentError = "输入载荷超过 Runtime 限制";
                }
                Deliver(
                    std::move(done),
                    ExecutorOutcome::Failed(ExecutionCode::kInvalidArgument, "输入载荷超过 Runtime 限制")
                );
                return;
            }
            if (Clock::now() >= budget.deadline) {
                Deliver(std::move(done), CallExpired(false));
                return;
            }
            bool cold = false;
            {
                std::lock_guard<std::mutex> lock(mutex);
                cold = options.activity->Active() >= options.configuration->execution.maxActiveExecutions &&
                       pending.size() >= options.configuration->execution.maxActiveExecutions;
            }
            if (request.input.IsMemory()) {
                if (cold && childOptions->files) {
                    if (auto failure = request.input.Spill(*childOptions->files)) {
                        Deliver(
                            std::move(done), ExecutorOutcome::Failed(ExecutionCode::kUnavailable, failure->message)
                        );
                        return;
                    }
                } else if (auto failure = request.input.MakeHot(options.configuration->execution.memoryBudget)) {
                    if (!childOptions->files || request.input.Spill(*childOptions->files)) {
                        Deliver(
                            std::move(done), ExecutorOutcome::Failed(ExecutionCode::kUnavailable, failure->message)
                        );
                        return;
                    }
                }
            }
            auto admissionLease = budget.preparedSessionLease
                                      ? std::move(budget.preparedSessionLease)
                                      : options.admission->AcquireSession(request.input.ByteSize());
            if (!admissionLease) {
                Deliver(
                    std::move(done),
                    ExecutorOutcome::Failed(ExecutionCode::kUnavailable, "插件实例共享准入容量已满或已关闭")
                );
                return;
            }
            run = std::make_shared<Run>(
                std::move(request), std::move(budget), std::move(done), std::move(admissionLease), drain.Acquire()
            );
            bool launch = false;
            bool accepted = false;
            // 失败分配的额度在锁外归还；容量通知会取得同一运行时锁。
            RuntimeActivity::Lease immediate;
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (state == ExecutionRuntimeState::kRunning) {
                    if (ready.empty()) {
                        immediate = options.activity->TryAcquire();
                    }
                    if (immediate) {
                        running.push_back(run);
                        run->RetainActivity(std::move(immediate));
                        launch = true;
                        accepted = true;
                    } else if (pending.size() + completingQueued.size() <
                                   options.configuration->execution.maxQueuedTasks &&
                               run->InputSize() <= options.configuration->execution.maxQueuedInputBytes - queuedSize) {
                        pending.push_back(run);
                        try {
                            ready.push_back(run);
                        } catch (...) {
                            pending.pop_back();
                            throw;
                        }
                        queuedSize += run->InputSize();
                        accepted = true;
                    }
                }
                condition.notify_all();
            }
            if (launch) {
                Launch(std::move(run));
            } else if (!accepted) {
                Deliver(
                    run->TakeCompletion(),
                    ExecutorOutcome::Failed(ExecutionCode::kUnavailable, "Runtime 不可用或执行队列容量已满")
                );
            }
        } catch (const std::exception& error) {
            ExecutorDone completion;
            if (run) {
                std::lock_guard<std::mutex> lock(mutex);
                if (run->HasCompletion()) {
                    completion = run->TakeCompletion();
                }
            } else {
                completion = std::move(done);
            }
            if (completion) {
                Deliver(
                    std::move(completion),
                    ExecutorOutcome::Failed(ExecutionCode::kInternal, "无法接纳计算：" + std::string(error.what()))
                );
            }
        }
    }

    void Launch(std::shared_ptr<Run> run)
    {
        try {
            std::thread worker([self = shared_from_this(), run] { self->Finish(run, self->Execute(run)); });
            worker.detach();
        } catch (const std::exception& error) {
            Finish(
                run, ExecutorOutcome::Failed(ExecutionCode::kInternal, "无法启动执行线程：" + std::string(error.what()))
            );
        }
    }

    // 调用方持有 mutex；队列次序是首次执行与原线程恢复共同的授予次序。
    std::shared_ptr<Run> DispatchReady()
    {
        while (!ready.empty()) {
            const auto run = ready.front();
            if (!run->HasCompletion() || run->EvaluateDeadline(Clock::now()) != Run::DeadlineState::kAvailable) {
                ready.pop_front();
                continue;
            }
            auto lease = options.activity->TryAcquire();
            if (!lease) {
                return {};
            }
            const bool resuming = run->IsResuming();
            run->RetainActivity(std::move(lease));
            ready.pop_front();
            if (resuming) {
                condition.notify_all();
                continue;
            }
            const auto position = std::find(pending.begin(), pending.end(), run);
            queuedSize -= run->InputSize();
            running.splice(running.end(), pending, position);
            return run;
        }
        return {};
    }

    void Suspend(const std::shared_ptr<Run>& run)
    {
        RuntimeActivity::Lease released;
        {
            std::lock_guard<std::mutex> lock(mutex);
            released = run->TakeActivity();
            run->MarkSuspended();
            condition.notify_all();
        }
        released.Reset();
        PrefetchPending();
    }

    bool Resume(const std::shared_ptr<Run>& run, const std::function<bool()>& stopRequested)
    {
        RuntimeActivity::Lease abandoned;
        try {
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (state != ExecutionRuntimeState::kRunning || !run->HasCompletion()) {
                    return false;
                }
                ready.push_back(run);
                run->MarkResuming();
                condition.notify_all();
            }
            while (!stopRequested()) {
                std::unique_lock<std::mutex> lock(mutex);
                if (state != ExecutionRuntimeState::kRunning || !run->HasCompletion()) {
                    break;
                }
                if (run->HasActivity()) {
                    return true;
                }
                // 只采样不透明取消查询；额度始终由 FIFO 调度器授予。
                condition.wait_for(lock, std::chrono::milliseconds(10));
            }
        } catch (...) {
            {
                std::lock_guard<std::mutex> lock(mutex);
                ready.remove(run);
                abandoned = run->TakeActivity();
                run->MarkSuspended();
                condition.notify_all();
            }
            throw;
        }
        {
            std::lock_guard<std::mutex> lock(mutex);
            ready.remove(run);
            abandoned = run->TakeActivity();
            run->MarkSuspended();
            condition.notify_all();
        }
        return false;
    }

    void PrefetchPending()
    {
        if (!options.configuration->execution.memoryBudget) {
            return;
        }
        std::vector<std::shared_ptr<Run>> upcoming;
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (state != ExecutionRuntimeState::kRunning) {
                return;
            }
            for (const auto& run : pending) {
                if (upcoming.size() == options.configuration->execution.maxActiveExecutions) {
                    break;
                }
                upcoming.push_back(run);
            }
        }
        for (const auto& run : upcoming) {
            if (Clock::now() < run->Budget().deadline) {
                try {
                    run->Prefetch(options.configuration->execution.memoryBudget);
                } catch (...) {
                    WARNLOG("跳过排队输入预取：载荷升温失败");
                }
            }
        }
    }

    ExecutorOutcome Execute(const std::shared_ptr<Run>& run)
    {
        std::unique_ptr<ChildCallSession> children;
        try {
            const auto stopRequested = [shutdown = options.shutdown, budget = run->Budget()] {
                return Clock::now() >= budget.deadline || shutdown->Deadline() != Clock::time_point::max() ||
                       (budget.stopRequested && budget.stopRequested());
            };
            if (stopRequested()) {
                return ExecutorOutcome::Failed(ExecutionCode::kUnavailable, "开始执行前调用已停止或过期");
            }
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (state != ExecutionRuntimeState::kRunning || !run->HasCompletion()) {
                    return ExecutorOutcome::Failed(ExecutionCode::kUnavailable, "执行启动前 Runtime 已停止接纳");
                }
                const auto now = Clock::now();
                if (run->EvaluateDeadline(now) != Run::DeadlineState::kAvailable) {
                    return CallExpired(false);
                }
                condition.notify_all();
            }
            {
                std::lock_guard<std::mutex> lock(mutex);
                run->BeginExecution(Clock::now(), options.configuration->execution.executionTimeout);
                condition.notify_all();
            }
            auto executionBudget = run->Budget();
            executionBudget.deadline = std::min(executionBudget.deadline, run->WatchdogDeadline());
            auto resume = [this, run, stopRequested] { return Resume(run, stopRequested); };
            children = std::make_unique<ChildCallSession>(
                run->Request(), std::move(executionBudget), childOptions,
                ChildCallHooks{[this, run] { Suspend(run); }, std::move(resume), run->Cleanup()}
            );
            const auto executionDeadline = std::min(run->Budget().deadline, run->WatchdogDeadline());
            auto context = children->MakeContext([stopRequested, executionDeadline] {
                return Clock::now() >= executionDeadline || stopRequested();
            });
            context.deadline = executionDeadline;
            context.maxResultSize = run->Request().operation.maxResultBytes;
            context.allowedThreads = options.configuration->execution.allowedThreads;
            // 文件只占磁盘；升温所得正文与执行包络共用同一份进程预留。
            std::unique_lock<std::mutex> inputLock(run->InputMutex());
            if (auto failure = run->Input().MakeHot(
                    options.configuration->execution.memoryBudget, memory::MemoryPriority::kCritical
                )) {
                return ExecutorOutcome::Failed(ExecutionCode::kUnavailable, failure->message);
            }
            auto inputMemory = run->Input().TakeMemoryLease();
            memory::MemoryLease envelope;
            const auto inputCapacity = run->Input().MemoryBytes().capacity() + 1;
            auto input = run->TakeInput(run->Request().operation.maxInputBytes);
            inputLock.unlock();
            if (const auto* failure = std::get_if<storage::FileFailure>(&input)) {
                return ExecutorOutcome::Failed(
                    ExecutionCode::kExecutionFailed, "读取任务输入失败：" + failure->message
                );
            }
            if (options.configuration->execution.memoryBudget) {
                const auto resultMaximum = run->Request().operation.maxResultBytes;
                auto required = options.configuration->execution.workingMemoryBytes;
                if (!options.configuration->execution.workingMemoryIncludesInputAndResult) {
                    if (inputCapacity > std::numeric_limits<std::size_t>::max() - required ||
                        resultMaximum > (std::numeric_limits<std::size_t>::max() - inputCapacity - required) / 2) {
                        return ExecutorOutcome::Failed(ExecutionCode::kUnavailable, "执行内存包络超出支持范围");
                    }
                    required += inputCapacity + 2 * resultMaximum;
                }
                required = std::max(required, inputCapacity);
                auto acquired = options.configuration->execution.memoryBudget->TryAcquire(
                    required - inputCapacity, memory::MemoryPriority::kCritical
                );
                if (!acquired) {
                    return ExecutorOutcome::Failed(
                        ExecutionCode::kUnavailable, "进程内存不足以同时容纳输入、工作区和候选结果"
                    );
                }
                envelope = std::move(*acquired);
            }
            context.m_reduceWorkingMemory = [&envelope](std::size_t bytes) {
                return !envelope || (bytes <= envelope.Size() && envelope.Resize(bytes));
            };
            if (context.stopRequested()) {
                return ExecutorOutcome::Failed(ExecutionCode::kCancelled, "读取任务输入后已请求结束");
            }
            ExecutionRequest algorithmRequest{
                run->Request().requestId, run->Request().operation.operation.name,
                std::get<std::string>(std::move(input)), std::move(inputMemory), run->TakeInputAdmission()
            };
            auto result = executor->Execute(algorithmRequest, context);
            // 作者可在子调用返回“实际执行尚未退出”后选择回退结果；后续预算失败也不能丢失该事实。
            run->ObserveChildContinuation(children->ExecutionMayContinue());
            const auto resultMaximum = run->Request().operation.maxResultBytes;
            if (result.IsSucceeded() && std::get<ExecutorSuccess>(result.value).result.size() > resultMaximum) {
                std::lock_guard<std::mutex> lock(mutex);
                ++rejectedResults;
            }
            // 作者失败诊断也可能占用整个工作区，必须在包络退额之前释放或压紧为有界元数据。
            result = BoundCandidateResult(std::move(result), resultMaximum);
            if (result.IsSucceeded() && envelope) {
                auto& success = std::get<ExecutorSuccess>(result.value);
                const auto capacity = success.result.capacity() + 1;
                if (capacity > envelope.Size() && !envelope.Resize(capacity)) {
                    return ExecutorOutcome::Failed(ExecutionCode::kUnavailable, "实际结果内存超过执行预留");
                }
                success.memory = envelope.Split(capacity);
            }
            if (!result.IsSucceeded() && children->ExecutionMayContinue()) {
                std::get<ExecutionFailure>(result.value).fact = execution_contract::ExecutionFact::kMayContinue;
            }
            return result;
        } catch (const ExecutionInterrupted& terminal) {
            const bool executionMayContinue =
                terminal.executionMayContinue || (children && children->ExecutionMayContinue());
            run->ObserveChildContinuation(executionMayContinue);
            return ExecutorOutcome::Failed(
                terminal.code, "执行在受控等待边界结束", {}, std::nullopt, executionMayContinue
            );
        } catch (const std::exception& error) {
            run->ObserveChildContinuation(children && children->ExecutionMayContinue());
            return ExecutorOutcome::Failed(
                ExecutionCode::kExecutionFailed, "执行过程异常：" + std::string(error.what()), {}, std::nullopt,
                children && children->ExecutionMayContinue()
            );
        } catch (...) {
            run->ObserveChildContinuation(children && children->ExecutionMayContinue());
            return ExecutorOutcome::Failed(
                ExecutionCode::kExecutionFailed, "执行过程发生未知异常", {}, std::nullopt,
                children && children->ExecutionMayContinue()
            );
        }
    }

    /** @brief 完成回调及其捕获对象清理后归还实际槽位；排队转移不刷新调用期限。 */
    void Finish(const std::shared_ptr<Run>& run, ExecutorOutcome result)
    {
        const auto maxResultSize = run->Request().operation.maxResultBytes;
        result = BoundCandidateResult(std::move(result), maxResultSize);
        ExecutorDone completion;
        bool fault = false;
        {
            std::lock_guard<std::mutex> lock(mutex);
            const auto now = Clock::now();
            const auto deadlineState = run->EvaluateDeadline(now);
            fault = state == ExecutionRuntimeState::kRunning && deadlineState == Run::DeadlineState::kWatchdogExpired;
            run->MarkExecutionReturned();
            if (run->Budget().executionLease) {
                run->Budget().executionLease->Returned();
            }
            if (fault) {
                state = ExecutionRuntimeState::kFaulted;
                result = ExecutorOutcome::Failed(ExecutionCode::kTimeout, "执行超时，Runtime 已进入故障状态");
            } else if (deadlineState != Run::DeadlineState::kAvailable) {
                // 停止已接管 Runtime 时仍须交付过期结果，不能让看门狗分类掩盖调用超时。
                result = CallExpired(false);
            }
            if (!result.IsSucceeded()) {
                if (run->ChildMayContinue()) {
                    std::get<ExecutionFailure>(result.value).fact = execution_contract::ExecutionFact::kMayContinue;
                }
                recentError = result.message.substr(0, 4096);
            }
            if (run->HasCompletion()) {
                completion = run->TakeCompletion();
            }
            condition.notify_all();
        }
        if (fault) {
            constexpr bool kRuntimeFault = true;
            options.shutdown->Request(options.configuration->execution.shutdownTimeout, kRuntimeFault);
        }
        const bool completionDelivered = bool(completion);
        if (completionDelivered) {
            Deliver(std::move(completion), std::move(result));
        }
        if (fault) {
            FailOutstanding();
        }
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (completionDelivered) {
                run->MarkCompletionReturned();
            }
        }
        ReleaseRun(run);
    }

    void ReleaseRun(const std::shared_ptr<Run>& run)
    {
        std::unique_lock<std::mutex> lock(mutex);
        const auto found = std::find(running.begin(), running.end(), run);
        if (found == running.end() || !run->IsDrained()) {
            condition.notify_all();
            return;
        }
        running.erase(found);
        condition.notify_all();
        lock.unlock();
        PrefetchPending();
    }

    /** @brief 取走未交付的完成权；实际算法和借用资源仍由 running 持有。 */
    void FailOutstanding()
    {
        std::lock_guard<std::mutex> lock(mutex);
        for (const auto& run : pending) {
            run->ScheduleNotification(ExecutorOutcome::Failed(ExecutionCode::kUnavailable, "Runtime 已故障或正在停止"));
        }
        completingQueued.splice(completingQueued.end(), pending);
        ready.clear();
        for (const auto& run : running) {
            run->ScheduleNotification(ExecutorOutcome::Failed(
                ExecutionCode::kUnavailable, "Runtime 已故障或正在停止", {}, std::nullopt, run->IsExecuting()
            ));
        }
        condition.notify_all();
    }

    void RunNotifications()
    {
        std::unique_lock<std::mutex> lock(mutex);
        while (true) {
            std::shared_ptr<Run> notification;
            bool queued = false;
            for (const auto& run : completingQueued) {
                if (run->HasNotification()) {
                    notification = run;
                    queued = true;
                    break;
                }
            }
            if (!notification) {
                for (const auto& run : running) {
                    if (run->HasNotification()) {
                        notification = run;
                        break;
                    }
                }
            }
            if (!notification) {
                const bool undelivered =
                    !pending.empty() ||
                    std::any_of(running.begin(), running.end(), [](const auto& run) { return run->HasCompletion(); });
                if (state != ExecutionRuntimeState::kRunning && !undelivered) {
                    return;
                }
                condition.wait(lock);
                continue;
            }
            auto completion = notification->TakeCompletion();
            auto result = notification->TakeNotification();
            lock.unlock();
            Deliver(std::move(completion), std::move(result));
            lock.lock();
            notification->MarkCompletionReturned();
            if (queued) {
                // 通知持有锁外最后引用；就绪索引不能延后到监控线程锁内销毁请求捕获。
                ready.remove(notification);
                queuedSize -= notification->InputSize();
                completingQueued.remove(notification);
            } else {
                lock.unlock();
                ReleaseRun(notification);
                lock.lock();
            }
            condition.notify_all();
            lock.unlock();
            // 最后一个请求引用可触发阻塞的退出报告，必须在 Runtime 锁外释放。
            notification.reset();
            lock.lock();
        }
    }

    void Monitor()
    {
        std::unique_lock<std::mutex> lock(mutex);
        while (state == ExecutionRuntimeState::kRunning) {
            auto next = DispatchReady();
            if (next) {
                lock.unlock();
                Launch(std::move(next));
                lock.lock();
                continue;
            }
            const auto now = Clock::now();
            auto deadline = Clock::time_point::max();
            std::shared_ptr<Run> expired;
            bool fault = false;
            bool executionMayContinue = false;
            for (const auto& run : running) {
                if (run->IsExecuting()) {
                    deadline = std::min(deadline, run->WatchdogDeadline());
                    if (run->EvaluateDeadline(now) == Run::DeadlineState::kWatchdogExpired) {
                        expired = run;
                        fault = true;
                        executionMayContinue = true;
                        break;
                    }
                }
                if (!run->HasCompletion()) {
                    continue;
                }
                deadline = std::min(deadline, run->Budget().deadline);
                if (!expired && run->EvaluateDeadline(now) == Run::DeadlineState::kCallExpired) {
                    expired = run;
                    executionMayContinue = run->IsExecuting();
                }
            }
            if (!expired) {
                for (auto iterator = pending.begin(); iterator != pending.end(); ++iterator) {
                    deadline = std::min(deadline, (*iterator)->Budget().deadline);
                    if ((*iterator)->EvaluateDeadline(now) == Run::DeadlineState::kCallExpired) {
                        expired = *iterator;
                        completingQueued.splice(completingQueued.end(), pending, iterator);
                        break;
                    }
                }
            }
            if (!expired) {
                if (deadline == Clock::time_point::max()) {
                    condition.wait(lock);
                } else {
                    condition.wait_until(lock, deadline);
                }
                continue;
            }
            const bool hasCompletion = expired->HasCompletion();
            if (hasCompletion && executionMayContinue) {
                recentError = "调用已超时，实际算法仍未退出";
            }
            if (fault) {
                state = ExecutionRuntimeState::kFaulted;
            }
            if (hasCompletion) {
                auto result = CallExpired(executionMayContinue);
                if (fault) {
                    constexpr bool kExecutionMayContinue = true;
                    result = ExecutorOutcome::Failed(
                        ExecutionCode::kTimeout, "执行超时，Runtime 已进入故障状态", {}, std::nullopt,
                        kExecutionMayContinue
                    );
                }
                expired->MarkTimedOut();
                expired->ScheduleNotification(std::move(result));
            }
            condition.notify_all();
            lock.unlock();
            if (fault) {
                constexpr bool kRuntimeFault = true;
                options.shutdown->Request(options.configuration->execution.shutdownTimeout, kRuntimeFault);
                FailOutstanding();
                return;
            }
            // 监视引用可能是请求最后所有者，最终报告不能持有 Runtime 锁。
            expired.reset();
            lock.lock();
        }
    }

    void RequestStop()
    {
        options.admission->Close();
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (state == ExecutionRuntimeState::kStopped || state == ExecutionRuntimeState::kStopping) {
                return;
            }
            state = ExecutionRuntimeState::kStopping;
            ++stopDrains;
            options.shutdown->Request(options.configuration->execution.shutdownTimeout);
            condition.notify_all();
        }
        // 回调可再次 RequestStop；排空计数防止 WaitStopped 越过未结束的排队回调。
        FailOutstanding();
        {
            std::lock_guard<std::mutex> lock(mutex);
            --stopDrains;
            condition.notify_all();
        }
    }

    bool Cancel(const std::string& taskId, ExecutionCode reason)
    {
        std::lock_guard<std::mutex> lock(mutex);
        for (auto iterator = pending.begin(); iterator != pending.end(); ++iterator) {
            const auto& run = *iterator;
            const auto& executionLease = run->Budget().executionLease;
            if (executionLease && executionLease->TaskId() == taskId) {
                run->ScheduleNotification(ExecutorOutcome::Failed(reason, "排队计算已取消"));
                completingQueued.splice(completingQueued.end(), pending, iterator);
                condition.notify_all();
                return true;
            }
        }
        for (const auto& run : running) {
            const auto& executionLease = run->Budget().executionLease;
            if (executionLease && executionLease->TaskId() == taskId) {
                run->ScheduleNotification(
                    ExecutorOutcome::Failed(reason, "计算已请求取消", {}, std::nullopt, run->IsExecuting())
                );
                condition.notify_all();
                return true;
            }
        }
        return false;
    }

    bool WaitStopped()
    {
        std::lock_guard<std::mutex> stopLock(stopMutex);
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (state == ExecutionRuntimeState::kRunning) {
                return false;
            }
        }
        std::unique_lock<std::mutex> lock(mutex);
        if (!condition.wait_until(lock, options.shutdown->Deadline(), [this] {
                return running.empty() && completingQueued.empty() && stopDrains == 0;
            })) {
            return false;
        }
        lock.unlock();
        if (!drain.WaitUntil(options.shutdown->Deadline())) {
            return false;
        }
        // 监视线程可能仍在请求最终报告中；先等待有界排空，不能用 join 绕过停止期限。
        if (monitor.joinable()) {
            monitor.join();
        }
        lock.lock();
        state = ExecutionRuntimeState::kStopped;
        condition.notify_all();
        lock.unlock();
        // 排空后必须等待通知线程释放其 Impl 借用，宿主才能同步销毁执行器与动态库。
        for (auto& thread : notificationWorkers) {
            if (thread.joinable()) {
                thread.join();
            }
        }
        return true;
    }

    std::shared_ptr<Plugin> executor;
    RuntimeDrain drain;
    ExecutionRuntimeOptions options;
    std::shared_ptr<const ChildCallOptions> childOptions;
    mutable std::mutex mutex;
    std::condition_variable condition;
    std::list<std::shared_ptr<Run>> ready;
    std::list<std::shared_ptr<Run>> pending;
    std::list<std::shared_ptr<Run>> running;
    std::list<std::shared_ptr<Run>> completingQueued;
    std::size_t queuedSize = 0;
    std::size_t rejectedInputs = 0;
    std::size_t rejectedResults = 0;
    std::string recentError;
    ExecutionRuntimeState state = ExecutionRuntimeState::kRunning;
    std::size_t stopDrains = 0;
    std::mutex stopMutex;
    std::thread monitor;
    std::array<std::thread, 2> notificationWorkers;
};

ExecutionRuntime::ExecutionRuntime(std::shared_ptr<Plugin> executor, ExecutionRuntimeOptions options)
    : m_impl(std::make_shared<Impl>(std::move(executor), std::move(options)))
{
    m_impl->StartMonitor();
}

ExecutionRuntime::~ExecutionRuntime()
{
    Stop();
}

void ExecutionRuntime::CalculateAsync(PluginExecutionTask request, ExecutorDone done)
{
    CalculateAsync(std::move(request), PluginExecutionBudget{}, std::move(done));
}

void ExecutionRuntime::CalculateAsync(PluginExecutionTask request, PluginExecutionBudget budget, ExecutorDone done)
{
    if (!done) {
        throw std::invalid_argument("计算完成函数不得为空");
    }
    const auto impl = m_impl;
    impl->CalculateTaskAsync(std::move(request), std::move(budget), std::move(done));
}

void ExecutionRuntime::Stop()
{
    RequestStop();
    WaitStopped();
}

void ExecutionRuntime::RequestStop()
{
    m_impl->RequestStop();
}

bool ExecutionRuntime::WaitStopped()
{
    return m_impl->WaitStopped();
}

bool ExecutionRuntime::Cancel(const std::string& taskId, ExecutionCode reason)
{
    return m_impl->Cancel(taskId, reason);
}

ExecutionRuntimeSnapshot ExecutionRuntime::Snapshot() const
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    const auto timedOut = std::count_if(m_impl->running.begin(), m_impl->running.end(), [](const auto& run) {
        return run->IsExecuting() && run->IsTimedOut();
    });
    ExecutionRuntimeSnapshot result{
        m_impl->state,
        m_impl->running.size(),
        m_impl->pending.size() + m_impl->completingQueued.size(),
        m_impl->queuedSize,
        static_cast<std::size_t>(timedOut),
        m_impl->rejectedInputs,
        m_impl->rejectedResults,
        m_impl->recentError
    };
    result.liveSessions = m_impl->running.size() + m_impl->pending.size() + m_impl->completingQueued.size();
    result.waiting = std::count_if(m_impl->running.begin(), m_impl->running.end(), [](const auto& run) {
        return run->IsSuspended();
    });
    result.resumeQueued = std::count_if(m_impl->running.begin(), m_impl->running.end(), [](const auto& run) {
        return run->IsResuming();
    });
    result.inputSize = m_impl->options.admission->Snapshot().inputSize;
    result.active = m_impl->options.activity->Active();
    return result;
}

ExecutionRuntimeState ExecutionRuntime::State() const
{
    return Snapshot().state;
}

const std::string& ExecutionRuntime::InstanceId() const noexcept
{
    return m_impl->options.configuration->instanceId;
}
}  // namespace dcp::plugin
