/** @file ComputeRuntime.cpp
 * @brief Plugin 有界排队、算法执行与完成通知。
 */

#include "ComputeRuntime.h"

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

struct ComputeRuntime::Impl : std::enable_shared_from_this<Impl>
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
        Run(TaskRequest request, PluginExecutionBudget budget, ExecutorDone done,
            std::shared_ptr<RuntimeAdmissionLease> admissionLease, RuntimeDrain::Lease drainLease)
            : m_drainLease(std::move(drainLease))
            , m_executionLease(budget.executionLease)
            , m_admissionLease(std::move(admissionLease))
            , m_request(std::move(request))
            , m_done(std::move(done))
            , m_budget(std::move(budget))
        {
        }
        const TaskRequest& Request() const { return m_request; }
        std::variant<std::string, storage::FileFailure> TakeInput(std::size_t maxBytes)
        {
            return std::move(m_request.input).TakeBytes(maxBytes);
        }
        const PluginExecutionBudget& Budget() const { return m_budget; }
        bool HasCompletion() const { return bool(m_done) && !m_callbackPending; }
        bool HasNotification() const { return m_notification.has_value(); }
        bool IsDrained() const { return m_executionReturned && !m_callbackPending; }
        bool IsExecuting() const { return m_executing; }
        bool IsTimedOut() const { return m_timedOut; }
        bool HasActivity() const { return m_hasActivity; }
        void MarkActivityAcquired() { m_hasActivity = true; }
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
        std::shared_ptr<ExecutionExitLease> m_executionLease;
        // 预算、完成捕获及请求先释放，再归还实例准入额度；执行退出租约仍保留到最终报告。
        std::shared_ptr<RuntimeAdmissionLease> m_admissionLease;
        TaskRequest m_request;
        ExecutorDone m_done;
        PluginExecutionBudget m_budget;
        Clock::time_point m_watchdogDeadline = Clock::time_point::max();
        bool m_executing = false;
        bool m_timedOut = false;
        bool m_executionReturned = false;
        bool m_callbackPending = false;
        bool m_hasActivity = false;
        std::optional<ExecutorOutcome> m_notification;
    };

    Impl(std::unique_ptr<PluginExecutor> runtimeExecutor, ComputeRuntimeOptions runtimeOptions)
        : executor(std::move(runtimeExecutor))
        , options(std::move(runtimeOptions))
    {
        constexpr auto kMaxTimeoutMs = std::numeric_limits<int>::max();
        if (!executor || options.maxRunning == 0 || options.allowedThreads == 0 || options.maxPayloadSize == 0 ||
            options.maxResultSize == 0 || (options.maxQueued != 0 && options.maxQueuedSize == 0)) {
            throw std::invalid_argument("Runtime 的执行器、执行槽、线程和字节预算必须有效");
        }
        if (options.executionTimeout.count() < 0 || options.executionTimeout.count() > kMaxTimeoutMs ||
            options.shutdownTimeout.count() <= 0 || options.shutdownTimeout.count() > kMaxTimeoutMs ||
            !options.shutdown) {
            throw std::invalid_argument("Runtime 的看门狗或停止期限超出支持范围，或缺少停止通知对象");
        }
        if (!options.activity) {
            options.activity = std::make_shared<RuntimeActivity>(options.maxRunning);
        }
        if (!options.admission) {
            options.admission = std::make_shared<RuntimeAdmission>(
                options.maxRunning + options.maxQueued,
                options.maxRunning * options.maxPayloadSize + options.maxQueuedSize
            );
        }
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
        // 即使禁用算法看门狗，调用期限仍须覆盖排队和不支持协作停止的外部算法。
        try {
            // 通知并发固定为两个，排队和运行请求仍覆盖其回调尾部，通知积压不会无界接纳。
            for (auto& thread : notificationWorkers) {
                thread = std::thread([self = shared_from_this()] { self->RunNotifications(); });
            }
            monitor = std::thread([self = shared_from_this()] { self->Monitor(); });
        } catch (...) {
            std::lock_guard<std::mutex> lock(mutex);
            state = ComputeRuntimeState::kStopping;
            condition.notify_all();
            throw;
        }
    }

    std::size_t ResultLimit(std::string_view operation) const noexcept
    {
        const auto found =
            std::find_if(options.enabledOperations.begin(), options.enabledOperations.end(), [&](const auto& enabled) {
                return enabled.operation == operation;
            });
        return found == options.enabledOperations.end() ? options.maxResultSize : found->maxResultSize;
    }

    void CalculateAsync(ExecutionRequest request, PluginExecutionBudget budget, ExecutorDone done)
    {
        if (!done) {
            throw std::invalid_argument("计算完成函数不得为空");
        }
        try {
            TaskRequest task{
                std::move(request.requestId), std::move(request.operation),
                payload::Payload(std::move(request.inputData))
            };
            CalculateTaskAsync(std::move(task), std::move(budget), std::move(done));
        } catch (const std::exception& error) {
            if (done) {
                Deliver(
                    std::move(done), ExecutorOutcome::Failed(
                                         ExecutionCode::kInternal, "准备本地任务输入异常：" + std::string(error.what())
                                     )
                );
            }
        }
    }

    void CalculateTaskAsync(TaskRequest request, PluginExecutionBudget budget, ExecutorDone done)
    {
        std::shared_ptr<Run> run;
        try {
            if (request.input.ByteSize() > options.maxPayloadSize) {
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
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (state == ComputeRuntimeState::kRunning) {
                    if (running.size() < options.maxRunning) {
                        running.push_back(run);
                        launch = true;
                        accepted = true;
                    } else if (pending.size() + completingQueued.size() < options.maxQueued &&
                               run->Request().input.ByteSize() <= options.maxQueuedSize - queuedSize) {
                        pending.push_back(run);
                        queuedSize += run->Request().input.ByteSize();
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
        while (run) {
            try {
                std::thread worker([self = shared_from_this(), run]() mutable {
                    // 一个实际执行线程连续消费下一项；排队请求不各自创建等待线程。
                    while (run) {
                        run = self->Finish(run, self->Execute(run));
                    }
                });
                worker.detach();
                return;
            } catch (const std::exception& error) {
                run = Finish(
                    run,
                    ExecutorOutcome::Failed(ExecutionCode::kInternal, "无法启动执行线程：" + std::string(error.what()))
                );
            }
        }
    }

    ExecutorOutcome Execute(const std::shared_ptr<Run>& run)
    {
        try {
            const auto stopRequested = [shutdown = options.shutdown, budget = run->Budget()] {
                return Clock::now() >= budget.deadline || shutdown->Deadline() != Clock::time_point::max() ||
                       (budget.stopRequested && budget.stopRequested());
            };
            if (!options.activity->Enter(stopRequested)) {
                return ExecutorOutcome::Failed(ExecutionCode::kUnavailable, "取得执行容量前调用已停止或过期");
            }
            {
                std::lock_guard<std::mutex> lock(mutex);
                run->MarkActivityAcquired();
                if (state != ComputeRuntimeState::kRunning || !run->HasCompletion()) {
                    return ExecutorOutcome::Failed(ExecutionCode::kUnavailable, "执行启动前 Runtime 已停止接纳");
                }
                const auto now = Clock::now();
                if (run->EvaluateDeadline(now) != Run::DeadlineState::kAvailable) {
                    return CallExpired(false);
                }
                run->BeginExecution(now, options.executionTimeout);
                condition.notify_all();
            }
            PluginExecutionContext context;
            const auto& binding = run->Budget().binding;
            if (binding) {
                context.taskId = binding->taskId;
                context.rootTaskId = binding->rootTaskId;
            }
            context.deadline = std::min(run->Budget().deadline, run->WatchdogDeadline());
            context.maxResultSize = ResultLimit(run->Request().operation);
            context.allowedThreads = options.allowedThreads;
            context.stopRequested = [stopRequested, deadline = context.deadline] {
                return Clock::now() >= deadline || stopRequested();
            };
            // 文件及其内存副本分别计费；预算租约先建立，算法输入先于该租约析构。
            std::shared_ptr<RuntimeAdmissionLease> memoryLease;
            if (!run->Request().input.IsMemory()) {
                memoryLease = options.admission->AcquireInputs(run->Request().input.ByteSize());
                if (!memoryLease) {
                    return ExecutorOutcome::Failed(ExecutionCode::kUnavailable, "文件输入转为算法字节的容量不足");
                }
            }
            auto input = run->TakeInput(options.maxPayloadSize);
            if (const auto* failure = std::get_if<storage::FileFailure>(&input)) {
                return ExecutorOutcome::Failed(
                    ExecutionCode::kExecutionFailed, "读取任务输入失败：" + failure->message
                );
            }
            if (context.stopRequested()) {
                return ExecutorOutcome::Failed(ExecutionCode::kCancelled, "读取任务输入后已请求结束");
            }
            ExecutionRequest algorithmRequest{
                run->Request().requestId, run->Request().operation, std::get<std::string>(std::move(input))
            };
            return executor->Execute(algorithmRequest, context);
        } catch (const std::exception& error) {
            return ExecutorOutcome::Failed(
                ExecutionCode::kExecutionFailed, "执行过程异常：" + std::string(error.what())
            );
        } catch (...) {
            return ExecutorOutcome::Failed(ExecutionCode::kExecutionFailed, "执行过程发生未知异常");
        }
    }

    /** @brief 完成回调及其捕获对象清理后归还实际槽位；排队转移不刷新调用期限。 */
    std::shared_ptr<Run> Finish(const std::shared_ptr<Run>& run, ExecutorOutcome result)
    {
        const auto maxResultSize = ResultLimit(run->Request().operation);
        const bool oversized =
            result.IsSucceeded() && std::get<ExecutorSuccess>(result.value).result.size() > maxResultSize;
        result = BoundCandidateResult(std::move(result), maxResultSize);
        ExecutorDone completion;
        bool fault = false;
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (oversized) {
                ++rejectedResults;
            }
            const auto now = Clock::now();
            const auto deadlineState = run->EvaluateDeadline(now);
            fault = state == ComputeRuntimeState::kRunning && deadlineState == Run::DeadlineState::kWatchdogExpired;
            run->MarkExecutionReturned();
            if (run->Budget().executionLease) {
                run->Budget().executionLease->Returned();
            }
            if (fault) {
                state = ComputeRuntimeState::kFaulted;
                result = ExecutorOutcome::Failed(ExecutionCode::kTimeout, "执行超时，Runtime 已进入故障状态");
            } else if (deadlineState != Run::DeadlineState::kAvailable) {
                // 停止已接管 Runtime 时仍须交付过期结果，不能让看门狗分类掩盖调用超时。
                result = CallExpired(false);
            }
            if (!result.IsSucceeded()) {
                recentError = result.message.substr(0, 4096);
            }
            if (run->HasCompletion()) {
                completion = run->TakeCompletion();
            }
            condition.notify_all();
        }
        if (fault) {
            constexpr bool kRuntimeFault = true;
            options.shutdown->Request(options.shutdownTimeout, kRuntimeFault);
        }
        const bool completionDelivered = bool(completion);
        if (completionDelivered) {
            Deliver(std::move(completion), std::move(result));
        }
        if (fault) {
            FailOutstanding();
        }
        std::lock_guard<std::mutex> lock(mutex);
        if (completionDelivered) {
            run->MarkCompletionReturned();
        }
        return ReleaseRun(run);
    }

    std::shared_ptr<Run> ReleaseRun(const std::shared_ptr<Run>& run)
    {
        const auto found = std::find(running.begin(), running.end(), run);
        if (found == running.end() || !run->IsDrained()) {
            condition.notify_all();
            return nullptr;
        }
        running.erase(found);
        if (run->HasActivity()) {
            options.activity->Leave();
        }
        std::shared_ptr<Run> next;
        if (state == ComputeRuntimeState::kRunning && !pending.empty()) {
            next = pending.front();
            queuedSize -= next->Request().input.ByteSize();
            running.splice(running.end(), pending, pending.begin());
        }
        condition.notify_all();
        return next;
    }

    /** @brief 取走未交付的完成权；实际算法和借用资源仍由 running 持有。 */
    void FailOutstanding()
    {
        std::lock_guard<std::mutex> lock(mutex);
        for (const auto& run : pending) {
            run->ScheduleNotification(ExecutorOutcome::Failed(ExecutionCode::kUnavailable, "Runtime 已故障或正在停止"));
        }
        completingQueued.splice(completingQueued.end(), pending);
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
                if (state != ComputeRuntimeState::kRunning && !undelivered) {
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
            std::shared_ptr<Run> next;
            if (queued) {
                queuedSize -= notification->Request().input.ByteSize();
                completingQueued.remove(notification);
            } else {
                next = ReleaseRun(notification);
            }
            condition.notify_all();
            lock.unlock();
            if (next) {
                Launch(std::move(next));
            }
            // 最后一个请求引用可触发阻塞的退出报告，必须在 Runtime 锁外释放。
            notification.reset();
            lock.lock();
        }
    }

    void Monitor()
    {
        std::unique_lock<std::mutex> lock(mutex);
        while (state == ComputeRuntimeState::kRunning) {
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
                if (run->HasCompletion()) {
                    deadline = std::min(deadline, run->Budget().deadline);
                    if (!expired && run->EvaluateDeadline(now) == Run::DeadlineState::kCallExpired) {
                        expired = run;
                        executionMayContinue = run->IsExecuting();
                    }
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
                state = ComputeRuntimeState::kFaulted;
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
                options.shutdown->Request(options.shutdownTimeout, kRuntimeFault);
            }
            if (fault) {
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
            if (state == ComputeRuntimeState::kStopped || state == ComputeRuntimeState::kStopping) {
                return;
            }
            state = ComputeRuntimeState::kStopping;
            ++stopDrains;
            options.shutdown->Request(options.shutdownTimeout);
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
            if (state == ComputeRuntimeState::kRunning) {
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
        state = ComputeRuntimeState::kStopped;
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

    std::unique_ptr<PluginExecutor> executor;
    RuntimeDrain drain;
    ComputeRuntimeOptions options;
    mutable std::mutex mutex;
    std::condition_variable condition;
    std::list<std::shared_ptr<Run>> pending;
    std::list<std::shared_ptr<Run>> running;
    std::list<std::shared_ptr<Run>> completingQueued;
    std::size_t queuedSize = 0;
    std::size_t rejectedInputs = 0;
    std::size_t rejectedResults = 0;
    std::string recentError;
    ComputeRuntimeState state = ComputeRuntimeState::kRunning;
    std::size_t stopDrains = 0;
    std::mutex stopMutex;
    std::thread monitor;
    std::array<std::thread, 2> notificationWorkers;
};

ComputeRuntime::ComputeRuntime(std::unique_ptr<PluginExecutor> executor, ComputeRuntimeOptions options)
    : m_impl(std::make_shared<Impl>(std::move(executor), std::move(options)))
{
    m_impl->StartMonitor();
}

ComputeRuntime::~ComputeRuntime()
{
    Stop();
}

void ComputeRuntime::CalculateAsync(ExecutionRequest request, ExecutorDone done)
{
    const auto impl = m_impl;
    PluginExecutionBudget budget;
    impl->CalculateAsync(std::move(request), std::move(budget), std::move(done));
}

void ComputeRuntime::CalculateAsync(ExecutionRequest request, PluginExecutionBudget budget, ExecutorDone done)
{
    const auto impl = m_impl;
    impl->CalculateAsync(std::move(request), std::move(budget), std::move(done));
}

void ComputeRuntime::CalculateTaskAsync(TaskRequest request, PluginExecutionBudget budget, ExecutorDone done)
{
    if (!done) {
        throw std::invalid_argument("计算完成函数不得为空");
    }
    const auto impl = m_impl;
    impl->CalculateTaskAsync(std::move(request), std::move(budget), std::move(done));
}

void ComputeRuntime::Stop()
{
    RequestStop();
    WaitStopped();
}

void ComputeRuntime::RequestStop()
{
    m_impl->RequestStop();
}

bool ComputeRuntime::WaitStopped()
{
    return m_impl->WaitStopped();
}

bool ComputeRuntime::Cancel(const std::string& taskId, ExecutionCode reason)
{
    return m_impl->Cancel(taskId, reason);
}

ComputeRuntimeSnapshot ComputeRuntime::Snapshot() const
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    const auto timedOut = std::count_if(m_impl->running.begin(), m_impl->running.end(), [](const auto& run) {
        return run->IsExecuting() && run->IsTimedOut();
    });
    return {
        m_impl->state,
        m_impl->running.size(),
        m_impl->pending.size() + m_impl->completingQueued.size(),
        m_impl->queuedSize,
        static_cast<std::size_t>(timedOut),
        m_impl->rejectedInputs,
        m_impl->rejectedResults,
        m_impl->recentError
    };
}

const PluginExecutionLimits& ComputeRuntime::Limits() const noexcept
{
    return m_impl->options;
}
std::size_t ComputeRuntime::ResultLimit(std::string_view operation) const noexcept
{
    return m_impl->ResultLimit(operation);
}
bool ComputeRuntime::SharesState(
    const RuntimeAdmission& admission, const RuntimeActivity& activity, const PluginShutdown& shutdown
) const noexcept
{
    return m_impl->options.admission.get() == &admission && m_impl->options.activity.get() == &activity &&
           m_impl->options.shutdown.get() == &shutdown;
}

ComputeRuntimeState ComputeRuntime::State() const
{
    return Snapshot().state;
}

const std::string& ComputeRuntime::InstanceId() const noexcept
{
    return m_impl->options.instanceId;
}
}  // namespace dcp::plugin
