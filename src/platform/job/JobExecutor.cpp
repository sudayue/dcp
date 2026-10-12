/** @brief 有界业务队列和合并唤醒驱动的 Job 派发 */

#include "JobExecutor.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <exception>
#include <mutex>
#include <optional>
#include <utility>

#include <bthread/bthread.h>
#include <bthread/execution_queue.h>

#include "infra/log/Log.h"

namespace dcp {
using execution_contract::ExecutionCode;
using execution_contract::ExecutionDone;
using execution_contract::ExecutionOutcome;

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
    using Outcome = std::variant<ExecutionOutcome, TaskOutcome>;
    using Complete = std::function<void(Outcome)>;
    using StartTask = std::function<void(Complete)>;
    struct Task
    {
        StartTask start;
        Complete complete;
        std::function<void()> cancel;
        std::size_t payloadBytes;
        std::string jobId{};
    };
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
            owner->Finish();
        }
        void Complete(Outcome result)
        {
            Impl::Complete completion;
            {
                std::lock_guard<std::mutex> lock(completionMutex);
                completion = std::move(task.complete);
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
        if (state != State::kStopped || options.maxInflight == 0 || options.queueCapacity == 0 ||
            options.queueMaxPayloadBytes == 0) {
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
        if (state != State::kRunning || pumpScheduled || queue.empty() || inflight >= options.maxInflight) {
            return true;
        }
        if (bthread::execution_queue_execute(pump, 0, &bthread::TASK_OPTIONS_NORMAL) != 0) {
            ERRLOG("JobExecutor 无法投递派发通知，关闭接纳");
            return false;
        }
        pumpScheduled = true;
        return true;
    }

    bool TrySubmit(Task task)
    {
        if (!task.start || !task.complete || !task.cancel) {
            return false;
        }
        bool scheduled = true;
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (state != State::kRunning || queue.size() >= options.queueCapacity ||
                task.payloadBytes > options.queueMaxPayloadBytes - queuedBytes) {
                return false;
            }
            const auto bytes = task.payloadBytes;
            try {
                queue.push_back(std::move(task));
            } catch (const std::exception& error) {
                ERRLOG("Job 入队失败：%s", error.what());
                return false;
            }
            queuedBytes += bytes;
            scheduled = WakeLocked();
        }
        if (!scheduled) {
            Close(true);
        }
        return true;
    }

    bool Cancel(const std::string& jobId)
    {
        if (jobId.empty()) {
            return false;
        }
        std::optional<Task> cancelled;
        {
            std::lock_guard<std::mutex> lock(mutex);
            const auto found =
                std::find_if(queue.begin(), queue.end(), [&jobId](const Task& task) { return task.jobId == jobId; });
            if (found == queue.end()) {
                return false;
            }
            queuedBytes -= found->payloadBytes;
            cancelled.emplace(std::move(*found));
            queue.erase(found);
        }
        try {
            cancelled->cancel();
        } catch (...) {
            ERRLOG("排队Job取消通知异常，输入仍会释放");
        }
        return true;
    }

    void Close(bool failed = false)
    {
        std::deque<Task> cancelled;
        {
            std::unique_lock<std::mutex> lock(mutex);
            condition.wait(lock, [this] { return state != State::kStarting && state != State::kClosing; });
            if (state != State::kRunning) {
                return;
            }
            state = State::kClosing;
            cancelled.swap(queue);
            queuedBytes = 0;
        }
        for (auto& task : cancelled) {
            try {
                if (failed) {
                    task.complete(ExecutionOutcome::Failed(ExecutionCode::kInternal, "无法派发 Job"));
                } else {
                    task.cancel();
                }
            } catch (...) {
                ERRLOG("Job 取消处理发生异常");
            }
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
            if (!condition.wait_for(lock, std::chrono::seconds(30), [this] { return inflight == 0; })) {
                WARNLOG("JobExecutor 排空超过 30 秒，继续等待 %zu 个任务", inflight);
                condition.wait(lock, [this] { return inflight == 0; });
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
            scheduled = WakeLocked();
            condition.notify_all();
        }
        if (!scheduled) {
            Close(true);
        }
    }

    void Pump()
    {
        constexpr std::size_t MAX_BATCH_SIZE = 32;
        for (std::size_t index = 0; index < MAX_BATCH_SIZE; ++index) {
            std::shared_ptr<Flight> flight;
            try {
                std::lock_guard<std::mutex> lock(mutex);
                if (state != State::kRunning || queue.empty() || inflight >= options.maxInflight) {
                    break;
                }
                flight = std::make_shared<Flight>(shared_from_this(), std::move(queue.front()));
                queuedBytes -= flight->task.payloadBytes;
                queue.pop_front();
                ++inflight;
            } catch (const std::exception& error) {
                ERRLOG("无法建立 Job 派发状态：%s", error.what());
                Close(true);
                break;
            }
            try {
                flight->task.start([flight](Outcome outcome) mutable { flight->Complete(std::move(outcome)); });
            } catch (const std::exception& error) {
                flight->Complete(
                    ExecutionOutcome::Failed(ExecutionCode::kInternal, "启动 Job 异常：" + std::string(error.what()))
                );
            } catch (...) {
                flight->Complete(ExecutionOutcome::Failed(ExecutionCode::kInternal, "启动 Job 发生未知异常"));
            }
        }
        bool scheduled = true;
        {
            std::lock_guard<std::mutex> lock(mutex);
            pumpScheduled = false;
            scheduled = WakeLocked();
        }
        if (!scheduled) {
            Close(true);
        }
        bthread_yield();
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
    std::deque<Task> queue;
    std::size_t queuedBytes = 0;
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
bool JobExecutor::TrySubmit(
    TaskStart start, ExecutionDone complete, std::function<void()> cancel, std::size_t payloadBytes, std::string jobId
)
{
    if (!start || !complete || !cancel) {
        return false;
    }
    return m_impl->TrySubmit(
        {[start = std::move(start)](Impl::Complete finished) {
             start([finished = std::move(finished)](ExecutionOutcome result) { finished(std::move(result)); });
         },
         [complete = std::move(complete)](Impl::Outcome result) {
             complete(std::get<ExecutionOutcome>(std::move(result)));
         },
         std::move(cancel), payloadBytes, std::move(jobId)}
    );
}
bool JobExecutor::TrySubmitTask(
    NativeTaskStart start, TaskDone complete, std::function<void()> cancel, std::size_t payloadBytes, std::string jobId
)
{
    if (!start || !complete || !cancel) {
        return false;
    }
    return m_impl->TrySubmit(
        {[start = std::move(start)](Impl::Complete finished) {
             start([finished = std::move(finished)](TaskOutcome result) { finished(std::move(result)); });
         },
         [complete = std::move(complete)](Impl::Outcome result) {
             if (auto* native = std::get_if<TaskOutcome>(&result)) {
                 complete(std::move(*native));
             } else {
                 auto& failure = std::get<ExecutionOutcome>(result);
                 complete(
                     {std::get<execution_contract::ExecutionFailure>(std::move(failure.value)),
                      std::move(failure.message)}
                 );
             }
         },
         std::move(cancel), payloadBytes, std::move(jobId)}
    );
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
    return m_impl->queue.size();
}
std::size_t JobExecutor::QueuedPayloadBytes() const
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    return m_impl->queuedBytes;
}
std::size_t JobExecutor::InflightTaskCount() const
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    return m_impl->inflight;
}
}  // namespace dcp
