/**
 * @file TaskDispatcher.h
 * @brief 任务分发器头文件
 *
 * 异步将任务分发给 Worker，使用 brpc file:// 命名服务实现负载均衡。
 * 分发失败时通过 RetryPolicy 配置的重试间隔进行延迟重试。
 *
 * @see dcp::RetryPolicy
 * @see dcp::v1::WorkerService
 */

#ifndef DCP_MANAGER_CORE_TASK_DISPATCHER_H
#define DCP_MANAGER_CORE_TASK_DISPATCHER_H

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <bthread/bthread.h>
#include <bthread/unstable.h>
#include <brpc/channel.h>
#include <brpc/controller.h>

#include "policy/RetryPolicy.h"
#include "scheduler.pb.h"

namespace dcp {

/**
 * @class TaskDispatcher
 * @brief 异步任务分发器（含重试）
 *
 * 通过 brpc file:// 命名服务（workers.list）将任务异步推送给 Worker。
 * 失败时按 RetryPolicy 进行延迟重试，析构时取消所有待处理定时器。
 */
class TaskDispatcher {
public:
    /**
     * @brief 任务失败回调类型
     * @param taskId 任务 ID
     * @param error 错误信息
     */
    using TaskFailedCallback = std::function<void(const std::string& taskId, const std::string& error)>;

    /**
     * @brief 构造函数
     */
    TaskDispatcher();

    /**
     * @brief 析构函数
     * 取消所有待处理重试定时器
     */
    ~TaskDispatcher();

    /**
     * @brief 初始化
     * @param workerFile Worker 列表文件路径（workers.list）
     * @param loadBalancer 负载均衡策略（默认 "rr"）
     * @return 是否成功
     */
    bool Init(const std::string& workerFile, const std::string& loadBalancer = "rr");

    /**
     * @brief 设置重试策略
     */
    void SetRetryPolicy(const RetryPolicy& policy) { m_retryPolicy = policy; }

    /**
     * @brief 设置任务失败回调
     */
    void SetTaskFailedCallback(TaskFailedCallback cb) { m_onTaskFailed = std::move(cb); }

    /**
     * @brief 异步分发任务
     * @param taskId 任务 ID
     * @param jobId 作业 ID
     * @param algorithm 算法类型
     * @param payloadJson 负载 JSON
     * @param attempt 当前尝试次数（0 表示首次）
     */
    void DispatchAsync(
        const std::string& taskId,
        const std::string& jobId,
        const std::string& algorithm,
        const std::string& payloadJson,
        uint32_t attempt);

private:
    /**
     * @brief 分发上下文（用于异步回调）
     */
    struct DispatchContext {
        std::string taskId;              ///< 任务 ID
        std::string jobId;               ///< 作业 ID
        std::string algorithm;           ///< 算法类型
        std::string payloadJson;         ///< 负载 JSON
        uint32_t attempt;                ///< 尝试次数
        TaskDispatcher* dispatcher;      ///< 分发器指针
        brpc::Controller* cntl = nullptr;       ///< RPC 控制器
        dcp::v1::ExecuteTaskResponse* response = nullptr;  ///< RPC 响应
    };

    static void OnTaskDoneStatic(DispatchContext* ctx);  ///< 完成回调静态包装
    void OnTaskDone(DispatchContext* ctx);               ///< 完成回调实现
    void ScheduleRetry(DispatchContext* ctx, uint64_t delayMs);  ///< 调度延迟重试
    static void OnRetryTimer(void* arg);                 ///< 重试定时器回调

    std::unique_ptr<brpc::Channel> m_channel;  ///< brpc 通道
    std::string m_loadBalancer;                 ///< 负载均衡策略
    RetryPolicy m_retryPolicy;                  ///< 重试策略
    TaskFailedCallback m_onTaskFailed;          ///< 任务失败回调
    std::atomic<bool> m_stopped{false};         ///< 停止标志（析构时置位）
    std::mutex m_timerMutex;                    ///< 定时器列表互斥锁
    std::vector<bthread_timer_t> m_pendingTimers;  ///< 待处理重试定时器
};

}  // namespace dcp

#endif  // DCP_MANAGER_CORE_TASK_DISPATCHER_H
