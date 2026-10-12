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
    std::string instanceId, std::size_t maxInputBytes, ExecutionAuthorizer authorize
)
    : m_instanceId(std::move(instanceId))
    , m_maxInputBytes(maxInputBytes)
    , m_authorize(std::move(authorize))
{
    if (!IsValidUuid(m_instanceId) || m_maxInputBytes == 0 || !m_authorize) {
        throw std::invalid_argument("执行授权 RPC 的进程身份、输入上限或端口无效");
    }
}

void TaskInvocationRpcSupport::AuthorizeExecution(
    google::protobuf::RpcController* controller, const task::v9::AuthorizeExecutionRequest* request,
    task::v9::AuthorizeExecutionResponse* response, google::protobuf::Closure* done
) const
{
    brpc::ClosureGuard guard(done);
    response->Clear();
    response->set_protocol_version(protocol::v9::kExecutionProtocolVersion);
    try {
        std::string error;
        auto metadata = request ? protocol::v9::ReadAuthorization(*request, m_maxInputBytes, error) : std::nullopt;
        std::optional<ExecutionOutcome> failure;
        if (!metadata) {
            failure = ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "执行确认元数据非法：" + error);
        } else if (request->expected_instance_id() != m_instanceId) {
            failure = ExecutionOutcome::Failed(ExecutionCode::kInstanceMismatch, "执行确认目的进程已更换");
        } else {
            failure = m_authorize(*metadata);
        }
        response->set_authorized(!failure);
        if (!failure && metadata) {
            response->set_remaining_timeout_ms(metadata->remainingTimeoutMs);
        }
        if (failure) {
            task_stream::v9::DeliveryOutcome failed;
            protocol::v9::WriteTaskReport(
                {}, {}, {}, {},
                {std::get<execution_contract::ExecutionFailure>(std::move(failure->value)), std::move(failure->message)
                },
                &failed
            );
            *response->mutable_error() = failed.error();
        }
    } catch (...) {
        if (controller) {
            controller->SetFailed("执行确认边界异常");
        }
    }
}
}  // namespace dcp::task_rpc
