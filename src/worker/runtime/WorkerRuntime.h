/**
 * @file WorkerRuntime.h
 * @brief Worker 运行时核心头文件
 *
 * 本文件定义了 WorkerRuntime 类，负责管理 Worker 的注册、心跳和任务执行。
 *
 * 使用 bthread 协程执行任务，实现轻量级高并发执行。
 * 采用 brpc 风格的回调通知机制，任务完成时主动通知调用者。
 *
 * @note 任务通过 Push 模式接收：Manager 主动调用 WorkerServiceImpl.ExecuteTask()
 *
 * @see dcp::WorkerSchedulerApi
 * @see dcp::BellhopAdapter
 */

#ifndef DCP_WORKER_RUNTIME_WORKER_RUNTIME_H
#define DCP_WORKER_RUNTIME_WORKER_RUNTIME_H

#include <cstdint>
#include <string>
#include <atomic>
#include <functional>
#include <memory>

#include "bthread/bthread.h"
#include "adapter/BellhopAdapter.h"
#include "model/JobModel.h"
#include "service/SchedulerServiceModel.h"

namespace dcp {

/**
 * @brief 异步任务上下文
 *
 * 用于在 bthread 协程中传递任务执行所需的所有信息
 */
struct AsyncTaskContext {
    std::string taskId;       ///< 任务 ID
    std::string jobId;        ///< 作业 ID
    std::string payloadJson;  ///< 任务负载 JSON
    uint32_t attempt;         ///< 尝试次数
    class WorkerRuntime* self; ///< WorkerRuntime 指针（用于 bthread 回调）
};

/**
 * @brief 任务执行结果
 *
 * 用于回调通知时传递任务执行结果
 */
struct TaskExecutionResult {
    std::string taskId;       ///< 任务 ID
    std::string jobId;        ///< 作业 ID
    bool success;             ///< 是否成功
    int32_t errorCode;        ///< 错误码
    std::string message;      ///< 消息
    std::string resultRef;    ///< 结果引用
};

/**
 * @brief 任务完成回调类型
 *
 * 参考 brpc::NewCallback 风格，任务完成时调用此回调
 */
using TaskDoneCallback = std::function<void(const TaskExecutionResult&)>;

/**
 * @class WorkerRuntime
 * @brief Worker 运行时核心
 *
 * 负责 Worker 的注册、心跳保活和任务执行。
 * 使用 bthread 协程实现轻量级高并发执行。
 * 采用 brpc 风格的回调通知机制。
 *
 * 任务通过 Push 模式接收：Manager 主动调用 WorkerServiceImpl.ExecuteTask()
 */
class WorkerRuntime {
public:
    /**
     * @brief 构造函数
     * @param endpoint Worker endpoint（唯一标识，格式：IP:PORT）
     * @param version Worker 版本号
     * @param schedulerApi 调度服务 API 接口
     * @param bellhopAdapter Bellhop 执行适配器
     * @param maxConcurrency 最大并发任务数（默认 4）
     */
    WorkerRuntime(
        const std::string& endpoint,
        const std::string& version,
        WorkerSchedulerApi* schedulerApi,
        const BellhopAdapter& bellhopAdapter,
        uint32_t maxConcurrency = 4);

    /**
     * @brief 析构函数
     *
     * 停止线程池并等待所有工作线程退出
     */
    ~WorkerRuntime();

    /**
     * @brief 注册 Worker
     * @return SimpleError 注册结果
     */
    SimpleError Register();

    /**
     * @brief 发送心跳
     * @param runningTaskCount 正在运行的任务数
     * @param idleSlotCount 空闲槽位数
     * @return SimpleError 心跳结果
     */
    SimpleError SendHeartbeat(uint32_t runningTaskCount, uint32_t idleSlotCount);

    /**
     * @brief 注销 Worker
     * @return SimpleError 注销结果
     */
    SimpleError Unregister();

    /**
     * @brief 获取当前正在运行的任务数
     * @return 正在运行的任务数
     */
    uint32_t GetRunningTaskCount() const;

    /**
     * @brief 获取当前空闲槽位数
     * @return 空闲槽位数
     */
    uint32_t GetIdleSlotCount() const;

    /**
     * @brief 获取最大并发数
     * @return 最大并发任务数
     */
    uint32_t GetMaxConcurrency() const { return m_maxConcurrency; }

    /**
     * @brief 提交任务到执行队列
     * @param context 任务上下文
     * @return true 成功接受，false 队列已满或已停止
     *
     * 供 WorkerServiceImpl 调用，将任务提交到线程池执行。
     */
    bool SubmitTask(const AsyncTaskContext& context);

    /**
     * @brief 设置任务完成回调
     * @param callback 回调函数，任务完成时调用
     *
     * 参考 brpc 异步 RPC 风格，任务执行完成时主动调用此回调通知调用者。
     * 回调在工作线程中执行，应注意线程安全。
     *
     * @example
     * runtime.SetTaskDoneCallback([](const TaskExecutionResult& result) {
     *     if (result.success) {
     *         LOG(INFO) << "Task completed: " << result.taskId;
     *     }
     * });
     */
    void SetTaskDoneCallback(TaskDoneCallback callback);

    /**
     * @brief 停止运行时
     *
     * 停止接收新任务，等待所有正在执行的任务完成
     */
    void Stop();

private:
    /**
     * @brief bthread 任务入口函数
     * @param arg AsyncTaskContext 指针
     * @return nullptr
     */
    static void* BthreadTaskEntry(void* arg);

    /**
     * @brief 执行单个任务
     * @param context 任务上下文
     */
    void ExecuteTaskInternal(const AsyncTaskContext& context);

    /**
     * @brief 通知任务完成
     * @param result 任务执行结果
     *
     * 调用回调通知调用者任务已完成
     */
    void NotifyTaskDone(const TaskExecutionResult& result);

    std::string m_endpoint;           ///< Worker endpoint（唯一标识）
    WorkerSchedulerApi* m_schedulerApi; ///< 调度服务 API 接口
    BellhopAdapter m_bellhopAdapter;  ///< Bellhop 执行适配器
    std::atomic<uint32_t> m_runningTaskCount;  ///< 当前正在运行的任务数
    uint32_t m_maxConcurrency;        ///< 最大并发任务数
    std::atomic<bool> m_stopped;      ///< 停止标志

    // 任务完成回调（brpc 风格）
    TaskDoneCallback m_taskDoneCallback;       ///< 任务完成回调
};

}  // namespace dcp

#endif  // DCP_WORKER_RUNTIME_WORKER_RUNTIME_H
