/**
 * @file TaskDispatcher.cpp
 * @brief 任务分发器实现
 *
 * 将任务推送给 Worker，支持同步和异步两种调用方式。
 */

#include "dispatcher/TaskDispatcher.h"

#include <memory>

#include <brpc/channel.h>
#include <brpc/closure_guard.h>
#include <brpc/controller.h>
#include <butil/logging.h>

#include "scheduler.pb.h"

namespace dcp {

TaskDispatcher::TaskDispatcher() : m_channel(), m_loadBalancer("rr") {}

TaskDispatcher::~TaskDispatcher() {
    m_stopped.store(true, std::memory_order_release);
}

bool TaskDispatcher::Init(const std::string& workerFile, const std::string& loadBalancer) {
    m_loadBalancer = loadBalancer;

    m_channel = std::make_unique<brpc::Channel>();
    brpc::ChannelOptions options;
    options.protocol = "baidu_std";
    options.connection_type = "pooled";
    options.connect_timeout_ms = 3000;
    options.timeout_ms = 120000;  // 2分钟超时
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

DispatchResult TaskDispatcher::DispatchSync(
    const std::string& taskId,
    const std::string& jobId,
    const std::string& payloadJson) {

    DispatchResult result;

    if (m_stopped.load(std::memory_order_acquire)) {
        result.success = false;
        result.message = "dispatcher stopped";
        return result;
    }

    if (!m_channel) {
        LOG(ERROR) << "TaskDispatcher not initialized, cannot dispatch: " << taskId;
        result.success = false;
        result.message = "dispatcher not initialized";
        return result;
    }

    LOG(INFO) << "Dispatching task (sync): " << taskId;

    dcp::v1::ExecuteTaskRequest request;
    request.set_task_id(taskId);
    request.set_job_id(jobId);
    request.set_payload_json(payloadJson);

    brpc::Controller cntl;
    dcp::v1::ExecuteTaskResponse response;
    dcp::v1::WorkerService_Stub stub(m_channel.get());
    stub.ExecuteTask(&cntl, &request, &response, nullptr);

    if (cntl.Failed()) {
        result.success = false;
        result.errorCode = cntl.ErrorCode();
        result.message = cntl.ErrorText();
        LOG(WARNING) << "Task dispatch failed: " << taskId << " error=" << cntl.ErrorText();
    } else {
        result.success = response.success();
        result.resultRef = response.result_ref();
        result.message = response.result_message();
        result.errorCode = response.code();
        LOG(INFO) << "Task dispatched: " << taskId << " success=" << result.success;
    }

    return result;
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

    LOG(INFO) << "Dispatching task (async): " << taskId << " attempt=" << attempt;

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

    bool failed = cntl->Failed() || response->code() != 0 || !response->success();

    if (!failed) {
        LOG(INFO) << "Task dispatched successfully: " << ctx->taskId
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

    // 不再内部重试，直接回调失败
    if (m_onTaskFailed) {
        m_onTaskFailed(ctx->taskId, errorText);
    }
    delete ctx;
}

}  // namespace dcp
