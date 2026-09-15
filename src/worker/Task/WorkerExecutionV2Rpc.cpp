/**
 * @file WorkerExecutionV2Rpc.cpp
 * @brief Master 到 Worker 的 v2 同步执行 RPC Adapter 实现
 */

#include "WorkerExecutionV2Rpc.h"

#include <utility>

#include <brpc/closure_guard.h>

#include "TaskService.h"

namespace dcp {
namespace {

using execution_contract::ExecutionCode;
using execution_contract::ExecutionOutcome;
using execution_contract::RouteKey;

dcp::worker::v2::WorkerCalculateResponse::ErrorCode ToProtoErrorCode(ExecutionCode code) noexcept
{
    using ProtoResponse = dcp::worker::v2::WorkerCalculateResponse;
    switch (code) {
        case ExecutionCode::kSucceeded:
            return ProtoResponse::UNSPECIFIED;
        case ExecutionCode::kInstanceMismatch:
            return ProtoResponse::INSTANCE_MISMATCH;
        case ExecutionCode::kInvalidArgument:
            return ProtoResponse::INVALID_ARGUMENT;
        case ExecutionCode::kNotFound:
            return ProtoResponse::NOT_FOUND;
        case ExecutionCode::kUnavailable:
            return ProtoResponse::UNAVAILABLE;
        case ExecutionCode::kExecutionFailed:
            return ProtoResponse::EXECUTION_FAILED;
        case ExecutionCode::kTimeout:
            return ProtoResponse::TIMEOUT;
        case ExecutionCode::kTransportFailure:
        case ExecutionCode::kInternal:
            return ProtoResponse::INTERNAL_ERROR;
    }
    return ProtoResponse::INTERNAL_ERROR;
}

void WriteOutcome(const ExecutionOutcome& outcome, dcp::worker::v2::WorkerCalculateResponse* response)
{
    response->set_success(outcome.IsSucceeded());
    response->set_error_code(ToProtoErrorCode(outcome.Code()));
    response->set_data(outcome.ResultJson());
    response->set_message(outcome.Message());
}

}  // namespace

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
        WriteOutcome(ExecutionOutcome::Failed(ExecutionCode::kInternal, "TaskService 未初始化"), response);
        return;
    }
    if (!m_ready.load(std::memory_order_acquire)) {
        WriteOutcome(ExecutionOutcome::Failed(ExecutionCode::kUnavailable, "Worker 尚未就绪"), response);
        return;
    }

    const auto routeKey = RouteKey::Parse(request->route_key());
    if (!routeKey.has_value()) {
        WriteOutcome(ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "route_key 无效"), response);
        return;
    }
    WriteOutcome(m_taskService->Calculate({*routeKey, request->data()}), response);
}

void WorkerExecutionV2Rpc::SetReady(bool ready)
{
    m_ready.store(ready, std::memory_order_release);
}

}  // namespace dcp
