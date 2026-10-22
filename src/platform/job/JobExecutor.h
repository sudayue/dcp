/** @brief 有界异步 Job 派发与排空 */
#ifndef DCP_PLATFORM_JOB_JOB_EXECUTOR_H
#define DCP_PLATFORM_JOB_JOB_EXECUTOR_H

#include <cstddef>
#include <functional>
#include <memory>
#include <string>

#include "JobOptions.h"
#include "contracts/PluginContract.h"
#include "transport/TaskExecution.h"

namespace dcp {

/** @brief 有界等待与容量事件驱动派发；在途计数仅用于真实尾部排空。 */
class JobExecutor
{
public:
    /** @brief true 表示已接管或终结；false 不接管完成权及输入，等待容量事件后再尝试。 */
    using TaskStart = std::function<bool(TaskDone)>;
    /** @brief 排队责任与其唯一正文共享所有权；正文仅由串行派发器调整驻留。 */
    struct Task
    {
        TaskStart start;
        TaskDone complete;
        std::function<void()> cancel;
        std::size_t payloadSize = 0;
        std::string jobId{};
        std::shared_ptr<payload::Payload> input{};
    };

    explicit JobExecutor(JobExecutorOptions options = {});
    ~JobExecutor();
    JobExecutor(const JobExecutor&) = delete;
    JobExecutor& operator=(const JobExecutor&) = delete;

    bool Start();
    /** @brief 接纳有界任务；失败不入队，接纳后的启动异常交付 complete */
    bool TrySubmit(Task task);
    /** @brief 合并容量或目录变化通知；没有待调度任务时不创建空派发。 */
    void Wake();
    /** @brief 撤销待调度Job；尝试中的取消在尝试返回后收敛，已经派发由任务树取消。 */
    bool Cancel(const std::string& jobId);
    /** @brief 关闭准入及新派发，在锁外取消排队项，不等待在途 RPC */
    void Close();
    /** @brief 排空完成尾部和派发设施；不得在自身启动或完成函数中调用 */
    void Stop();
    std::size_t QueuedTaskCount() const;
    std::size_t QueuedPayloadSize() const;
    std::size_t InflightTaskCount() const;

private:
    struct Impl;
    std::shared_ptr<Impl> m_impl;
};
}  // namespace dcp
#endif  // DCP_PLATFORM_JOB_JOB_EXECUTOR_H
