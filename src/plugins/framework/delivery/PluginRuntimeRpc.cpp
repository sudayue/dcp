
#include "PluginRuntimeRpc.h"

#include <memory>
#include <stdexcept>
#include <utility>

#include <brpc/closure_guard.h>
#include <brpc/controller.h>
#include <brpc/server.h>

#include "PluginTaskDelivery.h"
#include "dcp/ProtocolNamespaces.h"
#include "plugins/framework/execution/PluginRuntime.h"
#include "transport/ExecutionCodec.h"

namespace dcp::plugin {
PluginRuntimeRpc::PluginRuntimeRpc(PluginRuntime& runtime, PluginTaskDelivery* delivery)
    : m_runtime(runtime)
    , m_delivery(delivery)
{
}
bool PluginRuntimeRpc::RegisterServices(brpc::Server& server)
{
    if (server.AddService(
            static_cast<rpc::execution::ExecutionControlService*>(this), brpc::SERVER_DOESNT_OWN_SERVICE
        ) != 0) {
        return false;
    }
    return !m_delivery ||
           server.AddService(static_cast<rpc::task::PluginExecutionService*>(this), brpc::SERVER_DOESNT_OWN_SERVICE) ==
               0;
}
void PluginRuntimeRpc::ExecuteTask(
    google::protobuf::RpcController* controller, const rpc::task::TaskAssignment* request,
    rpc::task::BoundTaskResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);
    auto* transport = dynamic_cast<brpc::Controller*>(controller);
    if (!m_delivery || !transport || !request) {
        protocol::WriteExecutionError(
            {execution_contract::ExecutionCode::kInvalidArgument, {}, {}, execution_contract::ExecutionFact::kNotStarted
            },
            "插件未装配任务交付或接收协议非法", response->mutable_error()
        );
        return;
    }
    m_delivery->ExecuteTask(*transport, *request, *response);
}
void PluginRuntimeRpc::CancelExecution(
    google::protobuf::RpcController*, const rpc::execution::CancelExecutionRequest* request,
    rpc::execution::ExecutionControlResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);

    const auto reason = request ? protocol::ReadExecutionCode(request->reason()) : std::nullopt;
    if (!request || !reason || request->expected_instance_id() != m_runtime.InstanceId()) {
        return;
    }
    response->set_accepted(m_runtime.Cancel(request->task_id(), *reason));
}
void PluginRuntimeRpc::QueryExecutionState(
    google::protobuf::RpcController*, const rpc::execution::QueryExecutionStateRequest* request,
    rpc::execution::ExecutionStateResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);

    if (!request || request->task_id().empty() || request->expected_instance_id().empty()) {
        protocol::WriteExecutionError(
            {execution_contract::ExecutionCode::kInvalidArgument,
             {},
             {},
             execution_contract::ExecutionFact::kMayContinue},
            "执行状态查询缺少任务或实例引用", response->mutable_error()
        );
        return;
    }
    if (request->expected_instance_id() != m_runtime.InstanceId()) {
        protocol::WriteExecutionError(
            {execution_contract::ExecutionCode::kInstanceMismatch,
             {},
             {},
             execution_contract::ExecutionFact::kMayContinue},
            "执行状态查询的接收插件实例不匹配", response->mutable_error()
        );
        return;
    }
    const auto state = m_runtime.Find(request->task_id());
    if (!state) {
        response->set_unknown(true);
    }
    if (state) {
        protocol::WriteExecutionState(*state, response->mutable_state());
    }
}
}  // namespace dcp::plugin
