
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
    google::protobuf::RpcController*, const execution::v10::CancelExecutionRequest* request,
    execution::v10::ExecutionControlResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);

    const auto taskId =
        request && IsValidUuid(request->task_id()) ? std::optional<std::string>(request->task_id()) : std::nullopt;
    const auto reason = request ? protocol::v10::ReadExecutionCode(request->reason()) : std::nullopt;
    if (!taskId || !reason || request->expected_instance_id() != m_runtime.InstanceId()) {
        return;
    }
    response->set_accepted(m_runtime.Cancel(*taskId, *reason));
}
void PluginRuntimeRpc::QueryExecutionState(
    google::protobuf::RpcController*, const execution::v10::QueryExecutionStateRequest* request,
    execution::v10::ExecutionStateResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);

    const auto taskId =
        request && IsValidUuid(request->task_id()) ? std::optional<std::string>(request->task_id()) : std::nullopt;
    if (!taskId || request->expected_instance_id() != m_runtime.InstanceId()) {
        return;
    }
    const auto state = m_runtime.Find(*taskId);
    if (!state) {
        response->set_unknown(true);
    }
    if (state) {
        protocol::v10::WriteExecutionState(*state, response->mutable_state());
    }
}
}  // namespace dcp::plugin
