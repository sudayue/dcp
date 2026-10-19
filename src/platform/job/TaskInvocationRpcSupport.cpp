#include "TaskInvocationRpcSupport.h"

#include <stdexcept>
#include <utility>

#include <brpc/closure_guard.h>

#include "infra/identity/Uuid.h"
#include "transport/ExecutionCodec.h"

namespace dcp::task_rpc {
using execution_contract::ExecutionCode;
using execution_contract::ExecutionOutcome;

TaskInvocationRpcSupport::TaskInvocationRpcSupport(std::string instanceId, ExecutionAuthorizer authorize)
    : m_instanceId(std::move(instanceId))
    , m_authorize(std::move(authorize))
{
    if (!IsValidUuid(m_instanceId) || !m_authorize) {
        throw std::invalid_argument("执行授权 RPC 的进程身份或端口无效");
    }
}

void TaskInvocationRpcSupport::ConfirmTaskBinding(
    google::protobuf::RpcController* controller, const task::v12::TaskAssignment* request,
    task::v12::BoundTaskResponse* response, google::protobuf::Closure* done
) const
{
    brpc::ClosureGuard guard(done);
    response->Clear();
    try {
        const auto receivedAt = std::chrono::steady_clock::now();
        const auto reject = [response](ExecutionOutcome failure) {
            protocol::v12::WriteExecutionError(
                std::get<execution_contract::ExecutionFailure>(failure.value), std::move(failure.message),
                response->mutable_error()
            );
        };
        std::string error;
        auto metadata = request ? protocol::v12::ReadAssignment(*request, error) : std::nullopt;
        if (!metadata) {
            reject(ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "任务确认元数据非法：" + error));
            return;
        }
        const auto& receiver = metadata->binding.controlInstanceId;
        if (receiver != m_instanceId) {
            reject(ExecutionOutcome::Failed(ExecutionCode::kInstanceMismatch, "任务确认目的进程已更换"));
            return;
        }
        auto deadline = receivedAt + std::chrono::milliseconds(request->remaining_timeout());
        auto failure = m_authorize(*metadata, deadline);
        const auto left =
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count();
        if (failure) {
            reject(std::move(*failure));
            return;
        }
        if (left <= 0) {
            reject(ExecutionOutcome::Failed(ExecutionCode::kTimeout, "绑定确认返回前期限已到"));
            return;
        }
        response->set_remaining_timeout(static_cast<std::uint64_t>(left));
    } catch (...) {
        if (controller) {
            controller->SetFailed("任务确认边界异常");
        }
    }
}
}  // namespace dcp::task_rpc
