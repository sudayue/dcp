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
    google::protobuf::RpcController* controller, const task::v10::BoundTaskHeader* request,
    task::v10::BoundTaskResponse* response, google::protobuf::Closure* done
) const
{
    Confirm(controller, request, response, done, Purpose::kBindingConfirmation);
}
void TaskInvocationRpcSupport::ClaimExecution(
    google::protobuf::RpcController* controller, const task::v10::BoundTaskHeader* request,
    task::v10::BoundTaskResponse* response, google::protobuf::Closure* done
) const
{
    Confirm(controller, request, response, done, Purpose::kExecutionPermit);
}
void TaskInvocationRpcSupport::Confirm(
    google::protobuf::RpcController* controller, const task::v10::BoundTaskHeader* request,
    task::v10::BoundTaskResponse* response, google::protobuf::Closure* done, Purpose purpose
) const
{
    brpc::ClosureGuard guard(done);
    response->Clear();
    try {
        std::string error;
        auto metadata =
            request ? protocol::v10::ReadStreamAuthorization(*request, m_maxInputSize, error) : std::nullopt;
        std::optional<ExecutionOutcome> failure;
        if (!metadata) {
            failure = ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "任务确认元数据非法：" + error);
        } else {
            std::string receiver;
            if (purpose == Purpose::kExecutionPermit) {
                receiver = metadata->binding.nodeInstanceId;
                metadata->requesterInstanceId = metadata->binding.pluginInstanceId;
            } else {
                receiver = metadata->binding.controlInstanceId;
                metadata->requesterInstanceId = metadata->binding.nodeInstanceId;
            }
            if (receiver != m_instanceId) {
                failure = ExecutionOutcome::Failed(ExecutionCode::kInstanceMismatch, "任务确认目的进程已更换");
            } else {
                failure = m_authorize(*metadata);
            }
        }
        if (!failure && metadata) {
            response->set_remaining_timeout(metadata->remainingTimeout);
        } else if (failure) {
            task::v10::DeliveryOutcome encoded;
            protocol::v10::WriteTaskReport(
                {}, {}, {}, {},
                {std::get<execution_contract::ExecutionFailure>(std::move(failure->value)), std::move(failure->message)
                },
                &encoded
            );
            *response->mutable_error() = encoded.error();
        }
    } catch (...) {
        if (controller) {
            controller->SetFailed("任务确认边界异常");
        }
    }
}
}  // namespace dcp::task_rpc
