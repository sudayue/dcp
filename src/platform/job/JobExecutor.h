/** @brief 有界异步 Job 派发与排空 */
#ifndef DCP_PLATFORM_JOB_JOB_EXECUTOR_H
#define DCP_PLATFORM_JOB_JOB_EXECUTOR_H

#include <cstddef>
#include <functional>
#include <memory>
#include <string>

#include "JobOptions.h"
#include "contracts/ExecutionContract.h"
#include "transport/TaskExecution.h"

namespace dcp {

/** @brief 仅派发短时启动函数；并发窗口跟随完成责任，不占用等待线程 */
class JobExecutor
{
public:
    using TaskStart = std::function<void(execution_contract::ExecutionDone)>;

    explicit JobExecutor(JobExecutorOptions options = {});
    ~JobExecutor();
    JobExecutor(const JobExecutor&) = delete;
    JobExecutor& operator=(const JobExecutor&) = delete;

    bool Start();
    /** @brief 接纳有界任务；失败不入队，接纳后的启动异常交付 complete */
    bool TrySubmit(
        TaskStart start, execution_contract::ExecutionDone complete, std::function<void()> cancel,
        std::size_t payloadBytes, std::string jobId = {}
    );
    /** @brief 撤销指定未派发Job并锁外释放输入；已经派发返回false，实际执行由任务树取消。 */
    using NativeTaskStart = std::function<void(TaskDone)>;
    /** @brief 拥有型结果复用同一队列与派发窗口，不建立第二份任务队列。 */
    bool TrySubmitTask(
        NativeTaskStart start, TaskDone complete, std::function<void()> cancel, std::size_t payloadBytes,
        std::string jobId = {}
    );
    bool Cancel(const std::string& jobId);
    /** @brief 关闭准入及新派发，在锁外取消排队项，不等待在途 RPC */
    void Close();
    /** @brief 排空完成尾部和派发设施；不得在自身启动或完成函数中调用 */
    void Stop();
    std::size_t QueuedTaskCount() const;
    std::size_t QueuedPayloadBytes() const;
    std::size_t InflightTaskCount() const;

private:
    struct Impl;
    std::shared_ptr<Impl> m_impl;
};
}  // namespace dcp
#endif  // DCP_PLATFORM_JOB_JOB_EXECUTOR_H
