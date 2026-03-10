/**
 * @file WorkerServiceImpl.cpp
 * @brief Worker 端 RPC 服务实现文件
 *
 * 本文件实现了 WorkerServiceImpl 类，作为薄 RPC 适配层接收 Manager 的任务推送。
 * 实际任务执行由 WorkerRuntime 统一处理。
 *
 * @see dcp::WorkerServiceImpl
 */

#include "service/WorkerServiceImpl.h"

#include <brpc/controller.h>
#include <brpc/closure_guard.h>
#include <butil/logging.h>

#include "runtime/WorkerRuntime.h"

namespace dcp {

WorkerServiceImpl::WorkerServiceImpl(WorkerRuntime* runtime)
    : m_runtime(runtime) {
    LOG(INFO) << "WorkerServiceImpl created (thin RPC adapter)";
}

WorkerServiceImpl::~WorkerServiceImpl() {
    // 薄适配层，无需特殊清理
}

void WorkerServiceImpl::ExecuteTask(
    google::protobuf::RpcController* controller,
    const dcp::v1::ExecuteTaskRequest* request,
    dcp::v1::ExecuteTaskResponse* response,
    google::protobuf::Closure* done) {

    brpc::ClosureGuard guard(done);

    LOG(INFO) << "Received ExecuteTask request: taskId=" << request->task_id()
              << ", jobId=" << request->job_id();

    // 检查 runtime 是否可用
    if (!m_runtime) {
        response->set_code(500);
        response->set_message("runtime not initialized");
        LOG(ERROR) << "Runtime is null, reject task: " << request->task_id();
        return;
    }

    // 构建任务上下文
    AsyncTaskContext context;
    context.taskId = request->task_id();
    context.jobId = request->job_id();
    context.payloadJson = request->payload_json();
    context.attempt = 0;

    // 提交给 WorkerRuntime 执行
    bool accepted = m_runtime->SubmitTask(context);
    response->set_code(accepted ? 0 : 503);
    response->set_message(accepted ? "task accepted" : "worker overloaded");

    if (accepted) {
        LOG(INFO) << "Task submitted to runtime: taskId=" << context.taskId;
    } else {
        LOG(WARNING) << "Task rejected by runtime: taskId=" << context.taskId;
    }
}

}  // namespace dcp
