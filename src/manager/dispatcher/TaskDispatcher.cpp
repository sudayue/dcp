/**
 * @file TaskDispatcher.cpp
 * @brief 异步任务分发器实现（通过 bthread_timer_add 支持重试）
 *
 * 将任务异步推送给 Worker，失败时按 RetryPolicy 延迟重试。
 * 析构时取消所有待处理定时器，避免 use-after-free。
 */

#include "dispatcher/TaskDispatcher.h"

#include <memory>

#include <brpc/channel.h>
#include <brpc/closure_guard.h>
#include <brpc/controller.h>
#include <butil/logging.h>
#include <butil/time.h>

#include "scheduler.pb.h"

namespace dcp {

TaskDispatcher::TaskDispatcher() : m_channel(), m_loadBalancer("rr") {}

TaskDispatcher::~TaskDispatcher() {
    m_stopped.store(true, std::memory_order_release);
    std::lock_guard<std::mutex> lock(m_timerMutex);
    for (auto& timerId : m_pendingTimers) {
        bthread_timer_del(timerId);
    }
    m_pendingTimers.clear();
}

bool TaskDispatcher::Init(const std::string& workerFile, const std::string& loadBalancer) {
    m_loadBalancer = loadBalancer;

    m_channel = std::make_unique<brpc::Channel>();
    brpc::ChannelOptions options;
    options.protocol = "baidu_std";
    options.connection_type = "pooled";
    options.connect_timeout_ms = 3000;
    options.timeout_ms = 10000;
    options.enable_circuit_breaker = true;
    options.max_retry = 3;
    options.hc_option.health_check_path = "/health";
    options.hc_option.health_check_timeout_ms = 500;

    std::string namingService = "file://" + workerFile;
    if (m_channel->Init(namingService.c_str(), m_loadBalancer.c_str(), &options) != 0) {
        LOG(ERROR) << "Failed to init channel: " << namingService;
        return false;
    }

    LOG(INFO) << "TaskDispatcher initialized: naming_service=" << namingService
              << ", load_balancer=" << m_loadBalancer;
    return true;
}

void TaskDispatcher::DispatchAsync(
    const std::string& taskId,
    const std::string& jobId,
    const std::string& algorithm,
    const std::string& payloadJson,
    uint32_t attempt) {

    if (m_stopped.load(std::memory_order_acquire)) {
        return;
    }
    if (!m_channel) {
        LOG(ERROR) << "TaskDispatcher not initialized, cannot dispatch: " << taskId;
        return;
    }

    LOG(INFO) << "Dispatching task: " << taskId << " attempt=" << attempt;

    dcp::v1::ExecuteTaskRequest request;
    request.set_task_id(taskId);
    request.set_job_id(jobId);
    request.set_payload_json(payloadJson);

    auto* ctx = new DispatchContext{taskId, jobId, algorithm, payloadJson, attempt, this};
    ctx->cntl = new brpc::Controller();
    ctx->response = new dcp::v1::ExecuteTaskResponse();

    dcp::v1::WorkerService_Stub stub(m_channel.get());
    auto* done = google::protobuf::NewCallback(&TaskDispatcher::OnTaskDoneStatic, ctx);
    stub.ExecuteTask(ctx->cntl, &request, ctx->response, done);
}

void TaskDispatcher::OnTaskDoneStatic(DispatchContext* ctx) {
    ctx->dispatcher->OnTaskDone(ctx);
}

void TaskDispatcher::OnTaskDone(DispatchContext* ctx) {
    std::unique_ptr<brpc::Controller> cntlGuard(ctx->cntl);
    std::unique_ptr<dcp::v1::ExecuteTaskResponse> responseGuard(ctx->response);

    if (m_stopped.load(std::memory_order_acquire)) {
        delete ctx;
        return;
    }

    auto* cntl = ctx->cntl;
    auto* response = ctx->response;

    bool failed = cntl->Failed() || response->code() != 0;

    if (!failed) {
        LOG(INFO) << "Task dispatched: " << ctx->taskId
                  << " (remote=" << cntl->remote_side() << ")";
        delete ctx;
        return;
    }

    std::string errorText = cntl->Failed()
        ? cntl->ErrorText()
        : ("code=" + std::to_string(response->code()) + " " + response->message());

    LOG(WARNING) << "Task dispatch failed: " << ctx->taskId
                 << " attempt=" << ctx->attempt
                 << " error=" << errorText;

    ctx->attempt++;
    if (m_retryPolicy.CanRetry(ctx->attempt)) {
        uint64_t delayMs = m_retryPolicy.NextRetryDelayMs(ctx->attempt);
        LOG(INFO) << "Scheduling retry for task " << ctx->taskId
                  << " in " << delayMs << "ms (attempt=" << ctx->attempt << ")";
        ScheduleRetry(ctx, delayMs);
    } else {
        LOG(ERROR) << "Task " << ctx->taskId << " exhausted retries";
        if (m_onTaskFailed) {
            m_onTaskFailed(ctx->taskId, errorText);
        }
        delete ctx;
    }
}

void TaskDispatcher::ScheduleRetry(DispatchContext* ctx, uint64_t delayMs) {
    if (m_stopped.load(std::memory_order_acquire)) {
        delete ctx;
        return;
    }
    timespec ts = butil::milliseconds_from_now(delayMs);
    bthread_timer_t timerId;
    int rc = bthread_timer_add(&timerId, ts, &TaskDispatcher::OnRetryTimer, ctx);
    if (rc != 0) {
        LOG(ERROR) << "Failed to schedule retry timer for task " << ctx->taskId;
        if (m_onTaskFailed) {
            m_onTaskFailed(ctx->taskId, "failed to schedule retry timer");
        }
        delete ctx;
    } else {
        std::lock_guard<std::mutex> lock(m_timerMutex);
        m_pendingTimers.push_back(timerId);
    }
}

void TaskDispatcher::OnRetryTimer(void* arg) {
    auto* ctx = static_cast<DispatchContext*>(arg);
    if (ctx->dispatcher->m_stopped.load(std::memory_order_acquire)) {
        delete ctx;
        return;
    }
    ctx->dispatcher->DispatchAsync(
        ctx->taskId, ctx->jobId, ctx->algorithm, ctx->payloadJson, ctx->attempt);
    delete ctx;
}

}  // namespace dcp
