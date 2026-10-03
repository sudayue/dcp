/** @file PluginRuntime.cpp
 * @brief Plugin 有界排队、算法执行与完成通知。
 */
#include "PluginRuntime.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <exception>
#include <limits>
#include <list>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>

#include "Log/Log.h"

namespace dcp::plugin {
namespace {
using execution_contract::ExecutionCode;
using execution_contract::ExecutionDone;
using execution_contract::ExecutionOutcome;
using Clock = std::chrono::steady_clock;

/** @brief 完成权已转移，通知异常不能触发第二次交付。 */
void Deliver(ExecutionDone done, ExecutionOutcome result) noexcept
{
    try {
        done(std::move(result));
    } catch (const std::exception& error) {
        ERRLOG("Runtime 完成通知异常：%s", error.what());
    } catch (...) {
        ERRLOG("Runtime 完成通知发生未知异常");
    }
}

ExecutionOutcome BoundResult(ExecutionOutcome result, std::size_t maxResultBytes)
{
    if (result.IsSucceeded() && result.ResultData().size() > maxResultBytes) {
        return ExecutionOutcome::Failed(ExecutionCode::kExecutionFailed, "执行结果超过大小限制");
    }
    constexpr std::size_t kMaxDiagnosticBytes = 64 * 1024;
    if (result.Diagnostics().size() > std::min(maxResultBytes, kMaxDiagnosticBytes)) {
        return ExecutionOutcome::Failed(
            result.Code(), result.Message(), {}, result.ExternalCode(), result.ExecutionMayContinue()
        );
    }
    return result;
}

ExecutionOutcome CallExpired(bool executionMayContinue)
{
    return ExecutionOutcome::Failed(ExecutionCode::kTimeout, "调用期限已过", {}, std::nullopt, executionMayContinue);
}

}  // namespace

struct PluginRuntime::Impl : std::enable_shared_from_this<Impl>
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
        Run(ExecutionRequest request, PluginExecutionBudget budget, ExecutionDone done)
            : m_request(std::move(request))
            , m_done(std::move(done))
            , m_budget(budget)
        {
        }
        const ExecutionRequest& Request() const { return m_request; }
        const PluginExecutionBudget& Budget() const { return m_budget; }
        bool HasCompletion() const { return bool(m_done); }
        bool IsExecuting() const { return m_executing; }
        bool IsTimedOut() const { return m_timedOut; }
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
        ExecutionDone TakeCompletion() { return std::exchange(m_done, {}); }
        ExecutionDone ExpireCompletion()
        {
            m_timedOut = m_timedOut || (HasCompletion() && m_executing);
            return TakeCompletion();
        }
        void MarkExecutionReturned() { m_executing = false; }

    private:
        ExecutionRequest m_request;
        ExecutionDone m_done;
        PluginExecutionBudget m_budget;
        Clock::time_point m_watchdogDeadline = Clock::time_point::max();
        bool m_executing = false;
        bool m_timedOut = false;
    };

    Impl(std::unique_ptr<PluginExecutor> runtimeExecutor, PluginRuntimeOptions runtimeOptions)
        : executor(std::move(runtimeExecutor))
        , options(std::move(runtimeOptions))
    {
        constexpr auto kMaxTimeoutMs = std::numeric_limits<int>::max();
        if (!executor || options.maxRunning == 0 || options.allowedThreads == 0 || options.maxPayloadBytes == 0 ||
            options.maxResultBytes == 0 || (options.maxQueued != 0 && options.maxQueuedBytes == 0)) {
            throw std::invalid_argument("Runtime 的执行器、执行槽、线程和字节预算必须有效");
        }
        if (options.executionTimeout.count() < 0 || options.executionTimeout.count() > kMaxTimeoutMs ||
            options.shutdownTimeout.count() <= 0 || options.shutdownTimeout.count() > kMaxTimeoutMs ||
            !options.shutdown) {
            throw std::invalid_argument("Runtime 的看门狗或停止期限超出支持范围，或缺少停止通知对象");
        }
    }

    void StartMonitor()
    {
        // 即使禁用算法看门狗，调用期限仍须覆盖排队和不支持协作停止的外部算法。
        monitor = std::thread([self = shared_from_this()] { self->Monitor(); });
    }

    void CalculateAsync(ExecutionRequest request, PluginExecutionBudget budget, ExecutionDone done)
    {
        if (!done) {
            throw std::invalid_argument("计算完成函数不得为空");
        }
        std::shared_ptr<Run> run;
        try {
            if (request.input.data.size() > options.maxPayloadBytes || budget.maxResultBytes == 0) {
                {
                    std::lock_guard<std::mutex> lock(mutex);
                    ++rejectedInputs;
                    recentError = "输入载荷或结果预算超过 Runtime 限制";
                }
                Deliver(
                    std::move(done),
                    ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "输入载荷或结果预算超过 Runtime 限制")
                );
                return;
            }
            if (Clock::now() >= budget.deadline) {
                Deliver(std::move(done), CallExpired(false));
                return;
            }
            budget.maxResultBytes = std::min(options.maxResultBytes, budget.maxResultBytes);
            run = std::make_shared<Run>(std::move(request), budget, std::move(done));
            bool launch = false;
            bool accepted = false;
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (state == PluginRuntimeState::kRunning) {
                    if (running.size() < options.maxRunning) {
                        running.push_back(run);
                        launch = true;
                        accepted = true;
                    } else if (pending.size() < options.maxQueued &&
                               run->Request().input.data.size() <= options.maxQueuedBytes - queuedBytes) {
                        pending.push_back(run);
                        queuedBytes += run->Request().input.data.size();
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
                    ExecutionOutcome::Failed(ExecutionCode::kUnavailable, "Runtime 不可用或执行队列容量已满")
                );
            }
        } catch (const std::exception& error) {
            auto completion = run ? run->TakeCompletion() : std::move(done);
            if (completion) {
                Deliver(
                    std::move(completion),
                    ExecutionOutcome::Failed(ExecutionCode::kInternal, "无法接纳计算：" + std::string(error.what()))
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
                    ExecutionOutcome::Failed(ExecutionCode::kInternal, "无法启动执行线程：" + std::string(error.what()))
                );
            }
        }
    }

    ExecutionOutcome Execute(const std::shared_ptr<Run>& run)
    {
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (state != PluginRuntimeState::kRunning || !run->HasCompletion()) {
                return ExecutionOutcome::Failed(ExecutionCode::kUnavailable, "执行启动前 Runtime 已停止接纳");
            }
            const auto now = Clock::now();
            if (run->EvaluateDeadline(now) != Run::DeadlineState::kAvailable) {
                return CallExpired(false);
            }
            run->BeginExecution(now, options.executionTimeout);
            condition.notify_all();
        }
        try {
            PluginExecutionContext context;
            context.deadline = std::min(run->Budget().deadline, run->WatchdogDeadline());
            context.maxResultBytes = run->Budget().maxResultBytes;
            context.allowedThreads = options.allowedThreads;
            context.stopRequested = [shutdown = options.shutdown, deadline = context.deadline] {
                return Clock::now() >= deadline || shutdown->Deadline() != Clock::time_point::max();
            };
            auto result = executor->Execute(run->Request(), context);
            if (result.IsSucceeded() && result.ResultData().size() > run->Budget().maxResultBytes) {
                std::lock_guard<std::mutex> lock(mutex);
                ++rejectedResults;
            }
            return BoundResult(std::move(result), run->Budget().maxResultBytes);
        } catch (const std::exception& error) {
            return ExecutionOutcome::Failed(
                ExecutionCode::kExecutionFailed, "执行器异常：" + std::string(error.what())
            );
        } catch (...) {
            return ExecutionOutcome::Failed(ExecutionCode::kExecutionFailed, "执行器发生未知异常");
        }
    }

    /** @brief 完成回调及其捕获对象清理后归还实际槽位；排队转移不刷新调用期限。 */
    std::shared_ptr<Run> Finish(const std::shared_ptr<Run>& run, ExecutionOutcome result)
    {
        ExecutionDone completion;
        bool fault = false;
        {
            std::lock_guard<std::mutex> lock(mutex);
            const auto now = Clock::now();
            const auto deadlineState = run->EvaluateDeadline(now);
            fault = state == PluginRuntimeState::kRunning && deadlineState == Run::DeadlineState::kWatchdogExpired;
            run->MarkExecutionReturned();
            if (fault) {
                state = PluginRuntimeState::kFaulted;
                result = ExecutionOutcome::Failed(ExecutionCode::kTimeout, "执行超时，Runtime 已进入故障状态");
            } else if (deadlineState != Run::DeadlineState::kAvailable) {
                // 停止已接管 Runtime 时仍须交付过期结果，不能让看门狗分类掩盖调用超时。
                result = CallExpired(false);
            }
            if (!result.IsSucceeded()) {
                recentError = result.Message().substr(0, 4096);
            }
            completion = run->TakeCompletion();
            condition.notify_all();
        }
        if (fault) {
            options.shutdown->Request(options.shutdownTimeout, true);
        }
        if (completion) {
            Deliver(std::move(completion), std::move(result));
        }
        if (fault) {
            FailOutstanding();
        }
        std::lock_guard<std::mutex> lock(mutex);
        running.remove(run);
        std::shared_ptr<Run> next;
        if (state == PluginRuntimeState::kRunning && !pending.empty()) {
            next = pending.front();
            queuedBytes -= next->Request().input.data.size();
            running.splice(running.end(), pending, pending.begin());
        }
        condition.notify_all();
        return next;
    }

    /** @brief 取走未交付的完成权；实际算法和借用资源仍由 running 持有。 */
    void FailOutstanding()
    {
        while (true) {
            ExecutionDone completion;
            bool executionMayContinue = false;
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (!pending.empty()) {
                    queuedBytes -= pending.front()->Request().input.data.size();
                    completion = pending.front()->TakeCompletion();
                    pending.pop_front();
                } else {
                    const auto waiting = std::find_if(running.begin(), running.end(), [](const auto& run) {
                        return bool(run->HasCompletion());
                    });
                    if (waiting == running.end()) {
                        return;
                    }
                    completion = (*waiting)->TakeCompletion();
                    executionMayContinue = (*waiting)->IsExecuting();
                }
            }
            Deliver(
                std::move(completion),
                ExecutionOutcome::Failed(
                    ExecutionCode::kUnavailable, "Runtime 已故障或正在停止", {}, std::nullopt, executionMayContinue
                )
            );
        }
    }

    void Monitor()
    {
        std::unique_lock<std::mutex> lock(mutex);
        while (state == PluginRuntimeState::kRunning) {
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
                        queuedBytes -= expired->Request().input.data.size();
                        pending.erase(iterator);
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
            auto completion = expired->ExpireCompletion();
            if (completion && executionMayContinue) {
                recentError = "调用已超时，实际算法仍未退出";
            }
            if (fault) {
                state = PluginRuntimeState::kFaulted;
            }
            condition.notify_all();
            lock.unlock();
            if (fault) {
                options.shutdown->Request(options.shutdownTimeout, true);
            }
            if (completion) {
                auto result = CallExpired(executionMayContinue);
                if (fault) {
                    result = ExecutionOutcome::Failed(
                        ExecutionCode::kTimeout, "执行超时，Runtime 已进入故障状态", {}, std::nullopt, true
                    );
                }
                Deliver(std::move(completion), std::move(result));
            }
            if (fault) {
                FailOutstanding();
                return;
            }
            lock.lock();
        }
    }

    void RequestStop()
    {
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (state == PluginRuntimeState::kStopped || state == PluginRuntimeState::kStopping) {
                return;
            }
            state = PluginRuntimeState::kStopping;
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

    bool WaitStopped()
    {
        std::lock_guard<std::mutex> stopLock(stopMutex);
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (state == PluginRuntimeState::kRunning) {
                return false;
            }
        }
        if (monitor.joinable()) {
            monitor.join();
        }
        std::unique_lock<std::mutex> lock(mutex);
        if (!condition.wait_until(lock, options.shutdown->Deadline(), [this] {
                return running.empty() && stopDrains == 0;
            })) {
            return false;
        }
        state = PluginRuntimeState::kStopped;
        return true;
    }

    std::unique_ptr<PluginExecutor> executor;
    PluginRuntimeOptions options;
    mutable std::mutex mutex;
    std::condition_variable condition;
    std::list<std::shared_ptr<Run>> pending;
    std::list<std::shared_ptr<Run>> running;
    std::size_t queuedBytes = 0;
    std::size_t rejectedInputs = 0;
    std::size_t rejectedResults = 0;
    std::string recentError;
    PluginRuntimeState state = PluginRuntimeState::kRunning;
    std::size_t stopDrains = 0;
    std::mutex stopMutex;
    std::thread monitor;
};

PluginRuntime::PluginRuntime(std::unique_ptr<PluginExecutor> executor, PluginRuntimeOptions options)
    : m_impl(std::make_shared<Impl>(std::move(executor), std::move(options)))
{
    m_impl->StartMonitor();
}

PluginRuntime::~PluginRuntime()
{
    Stop();
}

void PluginRuntime::CalculateAsync(ExecutionRequest request, execution_contract::ExecutionDone done)
{
    const auto impl = m_impl;
    PluginExecutionBudget budget;
    budget.maxResultBytes = impl->options.maxResultBytes;
    impl->CalculateAsync(std::move(request), budget, std::move(done));
}

void PluginRuntime::CalculateAsync(
    ExecutionRequest request, PluginExecutionBudget budget, execution_contract::ExecutionDone done
)
{
    const auto impl = m_impl;
    impl->CalculateAsync(std::move(request), budget, std::move(done));
}

void PluginRuntime::Stop()
{
    RequestStop();
    WaitStopped();
}

void PluginRuntime::RequestStop()
{
    m_impl->RequestStop();
}

bool PluginRuntime::WaitStopped()
{
    return m_impl->WaitStopped();
}

PluginRuntimeSnapshot PluginRuntime::Snapshot() const
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    const auto timedOut = std::count_if(m_impl->running.begin(), m_impl->running.end(), [](const auto& run) {
        return run->IsExecuting() && run->IsTimedOut();
    });
    return {
        m_impl->state,
        m_impl->running.size(),
        m_impl->pending.size(),
        m_impl->queuedBytes,
        static_cast<std::size_t>(timedOut),
        m_impl->rejectedInputs,
        m_impl->rejectedResults,
        m_impl->recentError
    };
}

const PluginExecutionLimits& PluginRuntime::Limits() const noexcept
{
    return m_impl->options;
}

PluginRuntimeState PluginRuntime::State() const
{
    return Snapshot().state;
}

const std::string& PluginRuntime::InstanceId() const noexcept
{
    return m_impl->options.instanceId;
}
}  // namespace dcp::plugin
