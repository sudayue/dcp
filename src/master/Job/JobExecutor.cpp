/**
 * @file JobExecutor.cpp
 * @brief Master 有界异步 Job 执行器实现
 */

#include "JobExecutor.h"

#include <exception>
#include <utility>

#include "Log/Log.h"

namespace dcp {

JobExecutor::JobExecutor(JobExecutorOptions options) : m_options(options) {}

JobExecutor::~JobExecutor()
{
    Stop();
}

bool JobExecutor::Start()
{
    std::unique_lock<std::mutex> lock(m_mutex);
    while (m_stopInProgress) {
        m_lifecycleCondition.wait(lock);
    }
    if (m_started) {
        return true;
    }
    if (m_options.workerThreads == 0 || m_options.queueCapacity == 0) {
        return false;
    }

    m_stopping = false;
    try {
        for (std::size_t i = 0; i < m_options.workerThreads; ++i) {
            m_workers.emplace_back(&JobExecutor::RunWorker, this);
        }
    } catch (const std::exception& error) {
        ERRLOG("JobExecutor 启动线程失败：%s", error.what());
        m_stopping = true;
        std::vector<std::thread> workers;
        workers.swap(m_workers);
        lock.unlock();
        m_taskCondition.notify_all();
        for (auto& worker : workers) {
            worker.join();
        }
        lock.lock();
        m_stopping = false;
        return false;
    }

    m_started = true;
    m_accepting = true;
    return true;
}

bool JobExecutor::TrySubmit(std::function<void()> execute, std::function<void()> cancel)
{
    if (!execute || !cancel) {
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_started || !m_accepting || m_queue.size() >= m_options.queueCapacity) {
            return false;
        }
        m_queue.push_back({std::move(execute), std::move(cancel)});
    }
    m_taskCondition.notify_one();
    return true;
}

void JobExecutor::Stop()
{
    std::deque<Task> cancelledTasks;
    std::vector<std::thread> workers;
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        while (m_stopInProgress) {
            m_lifecycleCondition.wait(lock);
        }
        if (!m_started) {
            m_accepting = false;
            return;
        }
        m_stopInProgress = true;
        m_started = false;
        m_accepting = false;
        m_stopping = true;
        cancelledTasks.swap(m_queue);
        workers.swap(m_workers);
    }

    for (const auto& task : cancelledTasks) {
        InvokeNoThrow(task.cancel);
    }
    m_taskCondition.notify_all();
    for (auto& worker : workers) {
        worker.join();
    }

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_stopping = false;
        m_stopInProgress = false;
    }
    m_lifecycleCondition.notify_all();
}

std::size_t JobExecutor::QueuedTaskCount() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_queue.size();
}

void JobExecutor::RunWorker()
{
    while (true) {
        Task task;
        {
            std::unique_lock<std::mutex> lock(m_mutex);
            m_taskCondition.wait(lock, [this]() { return m_stopping || !m_queue.empty(); });
            if (m_queue.empty()) {
                if (m_stopping) {
                    return;
                }
                continue;
            }
            task = std::move(m_queue.front());
            m_queue.pop_front();
        }
        InvokeNoThrow(task.execute);
    }
}

void JobExecutor::InvokeNoThrow(const std::function<void()>& callback) noexcept
{
    try {
        callback();
    } catch (const std::exception& error) {
        ERRLOG("JobExecutor 回调异常：%s", error.what());
    } catch (...) {
        ERRLOG("JobExecutor 回调发生未知异常");
    }
}

}  // namespace dcp
