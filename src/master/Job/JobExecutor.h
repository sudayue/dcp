/**
 * @file JobExecutor.h
 * @brief Master 有界异步 Job 执行器
 */

#ifndef DCP_MASTER_JOB_JOB_EXECUTOR_H
#define DCP_MASTER_JOB_JOB_EXECUTOR_H

#include <condition_variable>
#include <cstddef>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace dcp {

/** @brief JobExecutor 固定线程与队列容量配置 */
struct JobExecutorOptions
{
    std::size_t workerThreads = 4;
    std::size_t queueCapacity = 1024;
};

/** @brief 固定线程数、有界队列、停止时收敛排队任务的执行器 */
class JobExecutor
{
public:
    explicit JobExecutor(JobExecutorOptions options = {});
    ~JobExecutor();

    JobExecutor(const JobExecutor&) = delete;
    JobExecutor& operator=(const JobExecutor&) = delete;

    /** @brief 启动固定数量的执行线程；幂等 */
    bool Start();

    /**
     * @brief 尝试提交任务
     * @param execute 执行回调
     * @param cancel Stop 清理尚未开始任务时的收敛回调
     * @return 已运行且队列有空位时返回 true
     */
    bool TrySubmit(std::function<void()> execute, std::function<void()> cancel);

    /** @brief 停止接收，取消排队任务，等待已开始任务结束并 join；幂等 */
    void Stop();

    /** @brief 当前排队任务数 */
    std::size_t QueuedTaskCount() const;

private:
    struct Task
    {
        std::function<void()> execute;
        std::function<void()> cancel;
    };

    void RunWorker();
    static void InvokeNoThrow(const std::function<void()>& callback) noexcept;

    JobExecutorOptions m_options;
    mutable std::mutex m_mutex;
    std::condition_variable m_taskCondition;
    std::condition_variable m_lifecycleCondition;
    std::deque<Task> m_queue;
    std::vector<std::thread> m_workers;
    bool m_started = false;
    bool m_accepting = false;
    bool m_stopping = false;
    bool m_stopInProgress = false;
};

}  // namespace dcp

#endif  // DCP_MASTER_JOB_JOB_EXECUTOR_H
