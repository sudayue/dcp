#include "TaskInvocationRpcSupport.h"

#include <stdexcept>
#include <utility>

#include <brpc/closure_guard.h>

#include "infra/identity/Uuid.h"
#include "transport/ExecutionCodec.h"

namespace dcp::task_rpc {
using execution_contract::ExecutionCode;
using execution_contract::ExecutionOutcome;

TaskInvocationRpcSupport::TaskInvocationRpcSupport(
    std::string instanceId, std::size_t maxInputSize, ExecutionAuthorizer authorize
)
    : m_instanceId(std::move(instanceId))
    , m_maxInputSize(maxInputSize)
    , m_authorize(std::move(authorize))
{
    if (!IsValidUuid(m_instanceId) || m_maxInputSize == 0 || !m_authorize) {
        throw std::invalid_argument("执行授权 RPC 的进程身份、输入上限或端口无效");
    }
}

void TaskInvocationRpcSupport::ConfirmTaskBinding(
    google::protobuf::RpcController* controller, const task::v11::TaskAssignment* request,
    task::v11::BoundTaskResponse* response, google::protobuf::Closure* done
) const
{
    brpc::ClosureGuard guard(done);
    response->Clear();
    try {
        const auto receivedAt = std::chrono::steady_clock::now();
        std::string error;
        auto metadata = request ? protocol::v11::ReadAssignment(*request, m_maxInputSize, error) : std::nullopt;
        std::optional<ExecutionOutcome> failure;
        if (!metadata) {
            failure = ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "任务确认元数据非法：" + error);
        } else {
            const auto& receiver = metadata->binding.controlInstanceId;
            if (receiver != m_instanceId) {
                failure = ExecutionOutcome::Failed(ExecutionCode::kInstanceMismatch, "任务确认目的进程已更换");
            } else {
                auto deadline = receivedAt + std::chrono::milliseconds(request->remaining_timeout());
                failure = m_authorize(*metadata, deadline);
                const auto left =
                    std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now())
                        .count();
                if (!failure && left <= 0) {
                    failure = ExecutionOutcome::Failed(ExecutionCode::kTimeout, "绑定确认返回前期限已到");
                } else if (!failure) {
                    response->set_remaining_timeout(static_cast<std::uint64_t>(left));
                }
            }
        }
        if (failure) {
            protocol::v11::WriteExecutionError(
                std::get<execution_contract::ExecutionFailure>(failure->value), std::move(failure->message),
                response->mutable_error()
            );
        }
    } catch (...) {
        if (controller) {
            controller->SetFailed("任务确认边界异常");
        }
    }
}
}  // namespace dcp::task_rpc
