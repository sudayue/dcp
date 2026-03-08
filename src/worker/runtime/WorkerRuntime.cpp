/**
 * @file WorkerRuntime.cpp
 * @brief Worker 运行时核心实现文件
 *
 * 本文件实现了 WorkerRuntime 类的所有方法，包括注册、心跳和任务执行等功能。
 * 使用 bthread 协程实现轻量级高并发执行。
 *
 * @note 任务通过 Push 模式接收：Manager 主动调用 WorkerServiceImpl.ExecuteTask()
 *
 * @see dcp::WorkerRuntime
 */

#include "runtime/WorkerRuntime.h"

#include "butil/logging.h"

namespace dcp {

/**
 * @brief 构造函数
 * @param endpoint Worker endpoint（唯一标识）
 * @param version Worker 版本号
 * @param schedulerApi 调度服务 API 接口
 * @param bellhopAdapter Bellhop 执行适配器
 * @param maxConcurrency 最大并发任务数
 */
WorkerRuntime::WorkerRuntime(
    const std::string& endpoint,
    const std::string& version,
    WorkerSchedulerApi* schedulerApi,
    const BellhopAdapter& bellhopAdapter,
    uint32_t maxConcurrency)
    : m_endpoint(endpoint),
      m_schedulerApi(schedulerApi),
      m_bellhopAdapter(bellhopAdapter),
      m_runningTaskCount(0),
      m_maxConcurrency(maxConcurrency),
      m_stopped(false) {

    (void)version;  // version 不再使用
    LOG(INFO) << "WorkerRuntime created: endpoint=" << endpoint
              << ", maxConcurrency=" << m_maxConcurrency;
}

/**
 * @brief 析构函数
 */
WorkerRuntime::~WorkerRuntime() {
    Stop();
}

/**
 * @brief 停止运行时
 */
void WorkerRuntime::Stop() {
    m_stopped.store(true, std::memory_order_release);
    
    // bthread 协程会自动清理，无需 join
    LOG(INFO) << "WorkerRuntime stopped";
}

/**
 * @brief 设置任务完成回调
 */
void WorkerRuntime::SetTaskDoneCallback(TaskDoneCallback callback) {
    m_taskDoneCallback = std::move(callback);
}

/**
 * @brief 通知任务完成
 */
void WorkerRuntime::NotifyTaskDone(const TaskExecutionResult& result) {
    // 调用回调（如果设置）
    if (m_taskDoneCallback) {
        m_taskDoneCallback(result);
    }
}

/**
 * @brief 注册 Worker
 */
SimpleError WorkerRuntime::Register() {
    dcp::v1::RegisterWorkerRequest request;
    request.set_endpoint(m_endpoint);

    dcp::v1::RegisterWorkerResponse response;
    m_schedulerApi->RegisterWorker(request, &response);

    SimpleError error;
    error.code = response.code();
    error.message = response.message();
    return error;
}

/**
 * @brief 发送心跳
 */
SimpleError WorkerRuntime::SendHeartbeat(uint32_t runningTaskCount, uint32_t idleSlotCount) {
    (void)runningTaskCount;
    (void)idleSlotCount;
    
    dcp::v1::HeartbeatRequest request;
    request.set_endpoint(m_endpoint);

    dcp::v1::HeartbeatResponse response;
    m_schedulerApi->Heartbeat(request, &response);

    SimpleError error;
    error.code = response.code();
    error.message = response.message();
    return error;
}

/**
 * @brief 注销 Worker
 */
SimpleError WorkerRuntime::Unregister() {
    dcp::v1::UnregisterWorkerRequest request;
    request.set_endpoint(m_endpoint);

    dcp::v1::UnregisterWorkerResponse response;
    m_schedulerApi->UnregisterWorker(request, &response);

    SimpleError error;
    error.code = response.code();
    error.message = response.message();
    return error;
}

/**
 * @brief bthread 任务入口函数
 */
void* WorkerRuntime::BthreadTaskEntry(void* arg) {
    AsyncTaskContext* context = static_cast<AsyncTaskContext*>(arg);
    WorkerRuntime* self = context->self;
    
    self->ExecuteTaskInternal(*context);
    
    delete context;
    return nullptr;
}

/**
 * @brief 执行单个任务
 */
void WorkerRuntime::ExecuteTaskInternal(const AsyncTaskContext& context) {
    LOG(INFO) << "Executing task: taskId=" << context.taskId;

    // 执行任务
    BellhopRunResult runResult = m_bellhopAdapter.RunTask(context.taskId, context.payloadJson);

    // 上报结果
    dcp::v1::ReportResultRequest reportRequest;
    reportRequest.set_task_id(context.taskId);
    reportRequest.set_success(runResult.success);
    reportRequest.set_result_ref(runResult.resultRef);
    reportRequest.set_message(runResult.message);

    dcp::v1::ReportResultResponse reportResponse;
    m_schedulerApi->ReportTaskResult(reportRequest, &reportResponse);

    m_runningTaskCount.fetch_sub(1, std::memory_order_relaxed);

    // 构建任务执行结果
    TaskExecutionResult result;
    result.taskId = context.taskId;
    result.jobId = context.jobId;
    result.success = runResult.success;
    result.errorCode = runResult.errorCode;
    result.message = runResult.message;
    result.resultRef = runResult.resultRef;

    // 通知任务完成（brpc 风格回调）
    NotifyTaskDone(result);

    if (runResult.success) {
        LOG(INFO) << "Task executed successfully: taskId=" << context.taskId
                  << ", resultRef=" << runResult.resultRef;
    } else {
        LOG(WARNING) << "Task execution failed: taskId=" << context.taskId
                     << ", errorCode=" << runResult.errorCode
                     << ", message=" << runResult.message;
    }

    if (reportResponse.code() != 0) {
        LOG(WARNING) << "ReportTaskResult failed: taskId=" << context.taskId
                     << ", code=" << reportResponse.code()
                     << ", message=" << reportResponse.message();
    }
}

/**
 * @brief 获取当前正在运行的任务数
 */
uint32_t WorkerRuntime::GetRunningTaskCount() const {
    return m_runningTaskCount.load(std::memory_order_relaxed);
}

/**
 * @brief 获取当前空闲槽位数
 */
uint32_t WorkerRuntime::GetIdleSlotCount() const {
    uint32_t running = m_runningTaskCount.load(std::memory_order_relaxed);
    return (running >= m_maxConcurrency) ? 0 : (m_maxConcurrency - running);
}

/**
 * @brief 提交任务到执行队列
 */
bool WorkerRuntime::SubmitTask(const AsyncTaskContext& context) {
    // 检查是否已停止
    if (m_stopped.load(std::memory_order_acquire)) {
        LOG(WARNING) << "SubmitTask rejected: runtime stopped, taskId=" << context.taskId;
        return false;
    }

    // 检查是否超载
    uint32_t running = m_runningTaskCount.load(std::memory_order_relaxed);
    if (running >= m_maxConcurrency) {
        LOG(WARNING) << "SubmitTask rejected: worker overloaded, taskId=" << context.taskId
                     << ", running=" << running << ", max=" << m_maxConcurrency;
        return false;
    }

    // 增加 running count 并启动 bthread 协程
    m_runningTaskCount.fetch_add(1, std::memory_order_relaxed);
    
    // 创建上下文副本（包含 this 指针）
    AsyncTaskContext* ctx = new AsyncTaskContext(context);
    ctx->self = this;
    
    bthread_t tid;
    if (bthread_start_background(&tid, nullptr, &WorkerRuntime::BthreadTaskEntry, ctx) != 0) {
        LOG(ERROR) << "Failed to start bthread for task: " << context.taskId;
        delete ctx;
        m_runningTaskCount.fetch_sub(1, std::memory_order_relaxed);
        return false;
    }

    LOG(INFO) << "Task submitted to bthread: taskId=" << context.taskId;
    return true;
}

}  // namespace dcp
