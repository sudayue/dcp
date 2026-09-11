/**
 * @file WorkerExecutionV2Rpc.cpp
 * @brief Master 到 Worker 的 v2 同步执行 RPC Adapter 实现
 */

#include "WorkerExecutionV2Rpc.h"

#include <utility>

#include <brpc/closure_guard.h>

#include "TaskService.h"

namespace dcp {

WorkerExecutionV2Rpc::WorkerExecutionV2Rpc(TaskService* taskService, std::string workerInstanceId)
    : m_taskService(taskService),
      m_workerInstanceId(std::move(workerInstanceId)),
      m_capacity(taskService == nullptr ? 0U : static_cast<std::uint32_t>(taskService->MaxTaskCount()))
{
}

void WorkerExecutionV2Rpc::WorkerProbe(google::protobuf::RpcController* controller,
                                       const dcp::worker::v2::WorkerProbeRequest* request,
                                       dcp::worker::v2::WorkerProbeResponse* response, google::protobuf::Closure* done)
{
    brpc::ClosureGuard doneGuard(done);
    (void)controller;
    (void)request;
    response->set_instance_id(m_workerInstanceId);
    response->set_capacity(m_capacity);
}

void WorkerExecutionV2Rpc::Calculate(google::protobuf::RpcController* controller,
                                     const dcp::worker::v2::WorkerCalculateRequest* request,
                                     dcp::worker::v2::WorkerCalculateResponse* response,
                                     google::protobuf::Closure* done)
{
    brpc::ClosureGuard doneGuard(done);
    (void)controller;
    if (request == nullptr || request->expected_instance_id().empty() ||
        request->expected_instance_id() != m_workerInstanceId) {
        response->set_success(false);
        response->set_error_code(dcp::worker::v2::WorkerCalculateResponse::INSTANCE_MISMATCH);
        response->set_message("Worker 执行实例失配");
        return;
    }
    if (m_taskService == nullptr) {
        response->set_success(false);
        response->set_message("TaskService 未初始化");
        return;
    }
    if (!m_ready.load(std::memory_order_acquire)) {
        response->set_success(false);
        response->set_message("Worker 尚未就绪");
        return;
    }

    const TaskCalculateResult result = m_taskService->Calculate({request->route_key(), request->data()});
    if (result.status.code != ResultCode::kOk) {
        response->set_success(false);
        response->set_message(result.status.message);
        return;
    }
    response->set_success(true);
    response->set_data(result.resultJson);
}

void WorkerExecutionV2Rpc::SetReady(bool ready)
{
    m_ready.store(ready, std::memory_order_release);
}

}  // namespace dcp
