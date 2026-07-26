/**
 * @file WorkerJobEventDispatcher.h
 * @brief Worker 有界异步任务事件投递器
 */

#ifndef DCP_WORKER_RUNTIME_WORKER_JOB_EVENT_DISPATCHER_H
#define DCP_WORKER_RUNTIME_WORKER_JOB_EVENT_DISPATCHER_H

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <string>
#include <unordered_map>

#include <bthread/bthread.h>
#include <bthread/condition_variable.h>
#include <bthread/mutex.h>

#include "Task/TaskCoordinator.h"
#include "worker_control.pb.h"

namespace dcp {

struct WorkerJobEventDispatcherOptions
{
    std::size_t maxPendingJobs = 1024;               ///< 待投递 Job 数量上限
    std::chrono::milliseconds retryDelay{200};       ///< 失败后的可中断重试间隔
    std::chrono::milliseconds rpcTimeout{500};       ///< 单次事件 RPC deadline
    std::chrono::milliseconds stopFlushBudget{500};  ///< 停机有限刷新总预算
};

struct WorkerJobEventDispatcherStats
{
    std::uint64_t coalescedEvents = 0;
    std::uint64_t droppedEvents = 0;
    std::size_t pendingJobs = 0;
};

class WorkerJobEventDispatcher
{
public:
    using SendFunction = std::function<void(const dcp::v1::ReportJobEventRequest&, dcp::v1::ReportJobEventResponse*,
                                            std::chrono::milliseconds)>;

    /** @brief 创建有界事件投递器；SendFunction 必须遵守传入的 RPC deadline */
    WorkerJobEventDispatcher(std::string endpoint, std::string workerInstanceId,
                             WorkerJobEventDispatcherOptions options, SendFunction send);
    /** @brief 停止并销毁事件投递器 */
    ~WorkerJobEventDispatcher();

    /** @brief 禁止复制事件投递器 */
    WorkerJobEventDispatcher(const WorkerJobEventDispatcher&) = delete;
    /** @brief 禁止复制赋值事件投递器 */
    WorkerJobEventDispatcher& operator=(const WorkerJobEventDispatcher&) = delete;

    /** @brief 启动后台投递 bthread @return 启动成功或已启动 */
    bool Start();
    /** @brief 非阻塞写入或按 Job 合并事件 @param event 不可变任务事件 */
    void Enqueue(const WorkerTaskEvent& event);
    /** @brief 在配置预算内有限刷新并 join 后台 bthread */
    void Stop();
    /** @brief 捕获队列计数 @return 合并、丢弃和待投递统计 */
    WorkerJobEventDispatcherStats CaptureStats() const;

private:
    /** @brief 判断事件状态是否为终态 */
    static bool IsTerminal(dcp::v1::JobState state);
    /** @brief bthread 静态入口 */
    static void* DispatchRoutine(void* argument);
    /** @brief 执行出队、发送、重试和停机刷新状态机 */
    void Run();
    /** @brief 为新事件按终态优先规则腾出队列空间 */
    bool TryMakeRoomNoLock(bool incomingTerminal);
    /** @brief 将内部事件转换为 Master RPC 请求 */
    dcp::v1::ReportJobEventRequest BuildRequest(const WorkerTaskEvent& event) const;

    std::string m_endpoint;
    std::string m_workerInstanceId;
    WorkerJobEventDispatcherOptions m_options;
    SendFunction m_send;

    mutable bthread::Mutex m_mutex;
    bthread::ConditionVariable m_condition;
    std::unordered_map<std::string, WorkerTaskEvent> m_pendingByJob;
    std::deque<std::string> m_order;
    std::uint64_t m_coalescedEvents = 0;
    std::uint64_t m_droppedEvents = 0;
    bool m_stopping = false;
    bool m_started = false;
    std::chrono::steady_clock::time_point m_stopDeadline;
    bthread_t m_bthread{};
};

}  // namespace dcp

#endif  // DCP_WORKER_RUNTIME_WORKER_JOB_EVENT_DISPATCHER_H
