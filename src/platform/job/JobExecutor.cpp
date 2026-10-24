/** @brief 有界业务队列和合并唤醒驱动的 Job 派发 */

#include "JobExecutor.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <exception>
#include <mutex>
#include <utility>
#include <vector>

#include <bthread/bthread.h>
#include <bthread/execution_queue.h>

#include "infra/log/Log.h"

namespace dcp {
using execution_contract::ExecutionCode;

struct JobExecutor::Impl : std::enable_shared_from_this<Impl>
{
    enum class State
    {
        kStopped,
        kStarting,
        kRunning,
        kClosing,
        kClosed,
        kDraining
    };
    enum class PendingDisposition
    {
        kCancel,
        kFail,
    };
    using Outcome = TaskOutcome;
    using Complete = std::function<void(Outcome)>;
    using StartTask = JobExecutor::TaskStart;
    using Task = JobExecutor::Task;
    struct Flight
    {
        Flight(std::shared_ptr<Impl> executor, Task pending)
            : owner(std::move(executor))
            , task(std::move(pending))
        {
        }
        ~Flight()
        {
            // 闭包可能引用 JobService；清理完毕后才允许 Stop 宣布窗口排空。
            task = {};
            if (counted) {
                owner->Finish();
            }
        }
        void Complete(Outcome result)
        {
            Impl::Complete completion;
            {
                std::lock_guard<std::mutex> lock(completionMutex);
                completion = std::exchange(task.complete, {});
            }
            if (!completion) {
                return;
            }
            try {
                completion(std::move(result));
            } catch (...) {
                ERRLOG("Job 终态处理发生异常");
            }
        }
        std::mutex completionMutex;
        std::shared_ptr<Impl> owner;
        Task task;
        bool counted = false;
        bool cancelled = false;  ///< 由 owner->mutex 保护，尝试返回前不销毁 start 捕获。
    };

    explicit Impl(JobExecutorOptions executorOptions)
        : options(executorOptions)
    {
    }

    bool Start()
    {
        std::unique_lock<std::mutex> lock(mutex);
        condition.wait(lock, [this] {
            return state != State::kStarting && state != State::kClosing && state != State::kDraining;
        });
        if (state == State::kRunning) {
            return true;
        }
        if (state != State::kStopped || options.queueCapacity == 0 || options.queueMaxPayloadSize == 0) {
            return false;
        }
        state = State::kStarting;
        lock.unlock();
        const int error = bthread::execution_queue_start(&pump, nullptr, &Impl::ExecutePump, this);
        lock.lock();
        state = error == 0 ? State::kRunning : State::kStopped;
        condition.notify_all();
        return error == 0;
    }

    /** @brief 锁内合并通知；默认 ExecutionQueue 从不原地执行业务函数 */
    bool WakeLocked()
    {
        if (state != State::kRunning || pumpScheduled || queue.empty()) {
            return true;
        }
        if (bthread::execution_queue_execute(pump, 0, &bthread::TASK_OPTIONS_NORMAL) != 0) {
            ERRLOG("JobExecutor 无法投递派发通知，关闭接纳");
            return false;
        }
        pumpScheduled = true;
        scanRemaining = queue.size();
        scanRevision = wakeRevision;
        return true;
    }

    void Wake()
    {
        bool scheduled = true;
        {
            std::lock_guard<std::mutex> lock(mutex);
            ++wakeRevision;
            scheduled = WakeLocked();
        }
        if (!scheduled) {
            Close(PendingDisposition::kFail);
        }
    }

    bool TrySubmit(Task task)
    {
        if (!task.start || !task.complete || !task.cancel) {
            return false;
        }
        auto pending = std::make_shared<Flight>(shared_from_this(), std::move(task));
        bool scheduled = true;
        {
            std::lock_guard<std::mutex> lock(mutex);
            const auto pendingCount = queue.size() + (attempting ? 1U : 0U);
            if (state != State::kRunning || pendingCount >= options.queueCapacity ||
                pending->task.payloadSize > options.queueMaxPayloadSize - queuedSize) {
                return false;
            }
            try {
                queue.push_back(pending);
            } catch (const std::exception& error) {
                ERRLOG("Job 入队失败：%s", error.what());
                return false;
            }
            queuedSize += pending->task.payloadSize;
            ++wakeRevision;
            scheduled = WakeLocked();
        }
        if (!scheduled) {
            Close(PendingDisposition::kFail);
        }
        return true;
    }

    bool Cancel(const std::string& jobId)
    {
        if (jobId.empty()) {
            return false;
        }
        std::shared_ptr<Flight> cancelled;
        {
            std::lock_guard<std::mutex> lock(mutex);
            const auto found = std::find_if(queue.begin(), queue.end(), [&jobId](const auto& pending) {
                return pending->task.jobId == jobId;
            });
            if (found == queue.end()) {
                if (attempting && attempting->task.jobId == jobId) {
                    attempting->cancelled = true;
                    return true;
                }
                return false;
            }
            cancelled = std::move(*found);
            queuedSize -= cancelled->task.payloadSize;
            queue.erase(found);
        }
        CancelPending(cancelled, PendingDisposition::kCancel);
        return true;
    }

    static void CancelPending(const std::shared_ptr<Flight>& pending, PendingDisposition disposition)
    {
        try {
            if (disposition == PendingDisposition::kFail) {
                pending->Complete(TaskOutcome::Failed(
                    ExecutionCode::kInternal, "无法派发 Job", execution_contract::ExecutionFact::kNotStarted
                ));
            } else {
                pending->task.cancel();
            }
        } catch (...) {
            ERRLOG("Job 取消处理发生异常");
        }
    }

    void Close(PendingDisposition disposition = PendingDisposition::kCancel)
    {
        std::deque<std::shared_ptr<Flight>> cancelled;
        {
            std::unique_lock<std::mutex> lock(mutex);
            condition.wait(lock, [this] { return state != State::kStarting && state != State::kClosing; });
            if (state != State::kRunning) {
                return;
            }
            state = State::kClosing;
            cancelled.swap(queue);
            queuedSize = attempting ? attempting->task.payloadSize : 0;
            if (attempting) {
                attempting->cancelled = true;
            }
        }
        for (const auto& pending : cancelled) {
            CancelPending(pending, disposition);
        }
        cancelled.clear();
        std::lock_guard<std::mutex> lock(mutex);
        state = State::kClosed;
        condition.notify_all();
    }

    void Stop()
    {
        Close();
        {
            std::unique_lock<std::mutex> lock(mutex);
            while (state != State::kClosed) {
                if (state == State::kStopped) {
                    return;
                }
                if (state == State::kRunning) {
                    lock.unlock();
                    Close();
                    lock.lock();
                } else {
                    condition.wait(lock);
                }
            }
            state = State::kDraining;
            if (!condition.wait_for(lock, std::chrono::seconds(30), [this] { return inflight == 0 && !attempting; })) {
                WARNLOG("JobExecutor 排空超过 30 秒，继续等待 %zu 个任务", inflight);
                condition.wait(lock, [this] { return inflight == 0 && !attempting; });
            }
        }
        bthread::execution_queue_stop(pump);
        bthread::execution_queue_join(pump);
        std::lock_guard<std::mutex> lock(mutex);
        pumpScheduled = false;
        state = State::kStopped;
        condition.notify_all();
    }

    void Finish()
    {
        bool scheduled = true;
        {
            std::lock_guard<std::mutex> lock(mutex);
            --inflight;
            ++wakeRevision;
            scheduled = WakeLocked();
            condition.notify_all();
        }
        if (!scheduled) {
            Close(PendingDisposition::kFail);
        }
    }

    void Pump()
    {
        try {
            PrepareInputs();
        } catch (const std::exception& error) {
            WARNLOG("排队输入驻留调整异常，保留原正文继续派发：%s", error.what());
        } catch (...) {
            WARNLOG("排队输入驻留调整发生未知异常，保留原正文继续派发");
        }
        constexpr std::size_t kMaxBatchSize = 32;
        for (std::size_t index = 0; index < kMaxBatchSize; ++index) {
            std::shared_ptr<Flight> flight;
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (state != State::kRunning || queue.empty() || scanRemaining == 0) {
                    break;
                }
                flight = std::move(queue.front());
                queue.pop_front();
                attempting = flight;
                --scanRemaining;
            }
            bool taken = true;
            try {
                taken = flight->task.start([flight](Outcome outcome) { flight->Complete(std::move(outcome)); });
            } catch (const std::exception& error) {
                flight->Complete(
                    TaskOutcome::Failed(ExecutionCode::kInternal, "启动 Job 异常：" + std::string(error.what()))
                );
            } catch (...) {
                flight->Complete(TaskOutcome::Failed(ExecutionCode::kInternal, "启动 Job 发生未知异常"));
            }
            bool cancelled = false;
            bool queueFailed = false;
            {
                std::lock_guard<std::mutex> lock(mutex);
                attempting.reset();
                if (taken) {
                    queuedSize -= flight->task.payloadSize;
                    ++inflight;
                    flight->counted = true;
                } else if (state != State::kRunning || flight->cancelled) {
                    queuedSize -= flight->task.payloadSize;
                    cancelled = true;
                } else {
                    try {
                        queue.push_back(flight);
                    } catch (...) {
                        queuedSize -= flight->task.payloadSize;
                        queueFailed = true;
                    }
                }
                condition.notify_all();
            }
            if (cancelled || queueFailed) {
                const auto disposition = queueFailed ? PendingDisposition::kFail : PendingDisposition::kCancel;
                CancelPending(flight, disposition);
            }
            if (queueFailed) {
                Close(PendingDisposition::kFail);
                break;
            }
        }
        bool scheduled = true;
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (scanRevision != wakeRevision) {
                scanRemaining = queue.size();
                scanRevision = wakeRevision;
            }
            if (state == State::kRunning && !queue.empty() && scanRemaining != 0) {
                scheduled = bthread::execution_queue_execute(pump, 0, &bthread::TASK_OPTIONS_NORMAL) == 0;
            } else {
                pumpScheduled = false;
            }
        }
        if (!scheduled) {
            Close(PendingDisposition::kFail);
        }
        bthread_yield();
    }

    void PrepareInputs()
    {
        if (!options.payloadStore || !options.memoryBudget) {
            return;
        }
        std::vector<std::shared_ptr<payload::Payload>> next;
        {
            std::lock_guard<std::mutex> lock(mutex);
            next.reserve(queue.size());
            for (const auto& pending : queue) {
                next.push_back(pending->task.input);
            }
        }
        // 先降冷，再用剩余额度预取；正在尝试或已经派发的正文不在快照内。
        for (std::size_t index = options.prefetchCount; index < next.size(); ++index) {
            if (next[index]) {
                if (const auto failure = next[index]->Spill(*options.payloadStore)) {
                    WARNLOG("排队输入落盘失败，保留原正文：%s", failure->message.c_str());
                }
            }
        }
        for (std::size_t index = 0; index < std::min(options.prefetchCount, next.size()); ++index) {
            if (next[index]) {
                // 预取失败仍可直接从文件发送，不能阻塞任务前进。
                (void)next[index]->MakeHot(options.memoryBudget);
            }
        }
    }

    static int ExecutePump(void* context, bthread::TaskIterator<int>& notifications)
    {
        if (!notifications.is_queue_stopped()) {
            auto* executor = static_cast<Impl*>(context);
            for (; notifications; ++notifications) {
                executor->Pump();
            }
        }
        return 0;
    }

    JobExecutorOptions options;
    mutable std::mutex mutex;
    std::condition_variable condition;
    State state = State::kStopped;
    std::deque<std::shared_ptr<Flight>> queue;
    std::shared_ptr<Flight> attempting;
    std::uint64_t wakeRevision = 0;
    std::uint64_t scanRevision = 0;
    std::size_t scanRemaining = 0;
    std::size_t queuedSize = 0;
    std::size_t inflight = 0;
    bthread::ExecutionQueueId<int> pump{};
    bool pumpScheduled = false;
};

JobExecutor::JobExecutor(JobExecutorOptions options)
    : m_impl(std::make_shared<Impl>(options))
{
}
JobExecutor::~JobExecutor()
{
    Stop();
}
bool JobExecutor::Start()
{
    return m_impl->Start();
}
bool JobExecutor::TrySubmit(Task task)
{
    return m_impl->TrySubmit(std::move(task));
}
void JobExecutor::Wake()
{
    m_impl->Wake();
}
bool JobExecutor::Cancel(const std::string& jobId)
{
    return m_impl->Cancel(jobId);
}
void JobExecutor::Close()
{
    m_impl->Close();
}
void JobExecutor::Stop()
{
    m_impl->Stop();
}
std::size_t JobExecutor::QueuedTaskCount() const
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    return m_impl->queue.size() + (m_impl->attempting ? 1U : 0U);
}
std::size_t JobExecutor::QueuedPayloadSize() const
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    return m_impl->queuedSize;
}
std::size_t JobExecutor::InflightTaskCount() const
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    return m_impl->inflight + (m_impl->attempting ? 1U : 0U);
}
}  // namespace dcp
