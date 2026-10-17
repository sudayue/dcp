
#include "PluginRuntimeRpc.h"

#include <memory>
#include <stdexcept>
#include <utility>

#include <brpc/closure_guard.h>
#include <brpc/controller.h>

#include "PluginRuntime.h"
#include "infra/identity/Uuid.h"
#include "transport/ExecutionCodec.h"

namespace dcp::plugin {
PluginRuntimeRpc::PluginRuntimeRpc(PluginRuntime& runtime)
    : m_runtime(runtime)
{
}
void PluginRuntimeRpc::CancelExecution(
    google::protobuf::RpcController*, const execution::v12::CancelExecutionRequest* request,
    execution::v12::ExecutionControlResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);

    const auto taskId =
        request && IsValidUuid(request->task_id()) ? std::optional<std::string>(request->task_id()) : std::nullopt;
    const auto reason = request ? protocol::v12::ReadExecutionCode(request->reason()) : std::nullopt;
    if (!taskId || !reason || request->expected_instance_id() != m_runtime.InstanceId()) {
        return;
    }
    response->set_accepted(m_runtime.Cancel(*taskId, *reason));
}
void PluginRuntimeRpc::QueryExecutionState(
    google::protobuf::RpcController*, const execution::v12::QueryExecutionStateRequest* request,
    execution::v12::ExecutionStateResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);

    const auto taskId =
        request && IsValidUuid(request->task_id()) ? std::optional<std::string>(request->task_id()) : std::nullopt;
    if (!taskId || !IsValidUuid(request->expected_instance_id())) {
        protocol::v12::WriteExecutionError(
            {execution_contract::ExecutionCode::kInvalidArgument,
             {},
             {},
             execution_contract::ExecutionFact::kMayContinue},
            "执行状态查询缺少合法任务或实例 UUID", response->mutable_error()
        );
        return;
    }
    if (request->expected_instance_id() != m_runtime.InstanceId()) {
        protocol::v12::WriteExecutionError(
            {execution_contract::ExecutionCode::kInstanceMismatch,
             {},
             {},
             execution_contract::ExecutionFact::kMayContinue},
            "执行状态查询的接收插件实例不匹配", response->mutable_error()
        );
        return;
    }
    const auto state = m_runtime.Find(*taskId);
    if (!state) {
        response->set_unknown(true);
    }
    if (state) {
        protocol::v12::WriteExecutionState(*state, response->mutable_state());
    }
}
}  // namespace dcp::plugin
