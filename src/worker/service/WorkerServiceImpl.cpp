/**
 * @file WorkerServiceImpl.cpp
 * @brief Worker 端 RPC 服务实现文件
 */

#include "service/WorkerServiceImpl.h"

#include <brpc/closure_guard.h>
#include <butil/logging.h>

#include "runtime/WorkerRuntime.h"

namespace dcp {

WorkerServiceImpl::WorkerServiceImpl(BellhopAdapter* bellhopAdapter, WorkerRuntime* runtime)
    : m_bellhopAdapter(bellhopAdapter),
      m_runtime(runtime) {
    LOG(INFO) << "WorkerServiceImpl created";
}

WorkerServiceImpl::~WorkerServiceImpl() = default;

void WorkerServiceImpl::ExecuteTask(google::protobuf::RpcController* controller,
                                    const dcp::v1::ExecuteTaskRequest* request,
                                    dcp::v1::ExecuteTaskResponse* response,
                                    google::protobuf::Closure* done) {
    (void)controller;
    brpc::ClosureGuard guard(done);

    if (m_bellhopAdapter == nullptr) {
        response->set_code(500);
        response->set_message("bellhop adapter not initialized");
        response->set_success(false);
        response->set_result_message("adapter not initialized");
        return;
    }

    // 增加运行任务计数
    if (m_runtime) {
        m_runtime->IncrementRunningCount();
    }

    BellhopRunResult runResult = m_bellhopAdapter->RunTask(request->task_id(), request->payload_json());

    // 减少运行任务计数
    if (m_runtime) {
        m_runtime->DecrementRunningCount();
    }

    response->set_code(runResult.success ? 0 : 1);
    response->set_message(runResult.success ? "ok" : "task failed");
    response->set_success(runResult.success);
    response->set_result_ref(runResult.resultRef);
    response->set_result_message(runResult.message);
}

}  // namespace dcp
