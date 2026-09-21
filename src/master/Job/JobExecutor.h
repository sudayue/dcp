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

#include "JobOptions.h"

namespace dcp {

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
     * @param payloadBytes 该任务持有的输入字节数，计入排队字节预算
     * @return 已运行、且队列条数与字节预算均有余量时返回 true
     * @note 两条上限任一耗尽即拒绝；拒绝时不计入字节预算，调用方无需回滚
     */
    bool TrySubmit(std::function<void()> execute, std::function<void()> cancel, std::size_t payloadBytes);

    /** @brief 停止接收，取消排队任务，等待已开始任务结束并 join；幂等 */
    void Stop();

    /** @brief 当前排队任务数 */
    std::size_t QueuedTaskCount() const;

    /** @brief 当前排队任务持有的输入字节总数 */
    std::size_t QueuedPayloadBytes() const;

private:
    /**
     * @brief 一个排队任务及其字节预算占用
     *
     * payloadBytes 随 Task 一同进出队列，使“字节离开总额”与“Task 离开 m_queue”成为
     * 同一事件，从而在出队、取消、异常三条路径上自然恰好结算一次。
     */
    struct Task
    {
        std::function<void()> execute;
        std::function<void()> cancel;
        std::size_t payloadBytes = 0;
    };

    /**
     * @brief 释放一个任务的字节预算占用
     * @note 调用方必须已持有 m_mutex；钳位避免任何路径下无符号下溢
     */
    void ReleaseBudgetLocked(std::size_t payloadBytes);

    void RunWorker();
    static void InvokeNoThrow(const std::function<void()>& callback) noexcept;

    JobExecutorOptions m_options;
    mutable std::mutex m_mutex;
    std::condition_variable m_taskCondition;
    std::condition_variable m_lifecycleCondition;
    std::deque<Task> m_queue;
    /// 不变量：等于 m_queue 内全部 Task::payloadBytes 之和；只在持有 m_mutex 时变更
    std::size_t m_queuedBytes = 0;
    std::vector<std::thread> m_workers;
    bool m_started = false;
    bool m_accepting = false;
    bool m_stopping = false;
    bool m_stopInProgress = false;
};

}  // namespace dcp

#endif  // DCP_MASTER_JOB_JOB_EXECUTOR_H
