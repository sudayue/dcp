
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
PluginRuntimeRpc::PluginRuntimeRpc(PluginRuntime& runtime, std::shared_ptr<TaskStream> streams)
    : m_runtime(runtime)
    , m_stream(std::move(streams))
{
    if (!m_stream) {
        throw std::invalid_argument("共用任务流不能缺失");
    }
}
void PluginRuntimeRpc::ConfigureObservation(PluginRuntimeObservation observation)
{
    if (m_observation) {
        throw std::logic_error("插件观测端口只能在监听启动前装配一次");
    }
    m_observation = std::move(observation);
}
void PluginRuntimeRpc::Probe(
    google::protobuf::RpcController* controller, const v9::ProbeRequest* request, v9::ProbeResponse* response,
    google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);
    if (!request || request->protocol_version() != protocol::v9::kExecutionProtocolVersion) {
        if (controller) {
            controller->SetFailed("插件 Probe 协议不兼容或 Runtime 不可用");
        }
        return;
    }
    response->Clear();
    protocol::v9::WriteAdvertisement(m_runtime.Advertisement(), response->mutable_plugin());
    response->set_instance_id(m_runtime.InstanceId());
    response->set_instance_name(m_runtime.InstanceName());
    response->set_protocol_version(protocol::v9::kExecutionProtocolVersion);
    const auto snapshot = m_runtime.Snapshot();
    response->set_running(snapshot.compute.running);
    response->set_queued(snapshot.compute.queued);
    response->set_queued_bytes(snapshot.compute.queuedBytes);
    response->set_rejected_inputs(snapshot.compute.rejectedInputs);
    response->set_rejected_results(snapshot.compute.rejectedResults);
    response->set_timed_out_running(snapshot.compute.timedOutRunning);
    response->set_recent_error(snapshot.compute.recentError);
    response->set_stopping(
        snapshot.stopping || snapshot.workflow.stopping || snapshot.compute.state != ComputeRuntimeState::kRunning
    );
    response->set_activity(snapshot.activity);
    response->set_live_sessions(snapshot.admission.sessions);
    response->set_retained_input_bytes(snapshot.admission.inputBytes);
    response->set_waiting(snapshot.workflow.waiting);
    response->set_resume_queued(snapshot.workflow.resumeQueued);
    response->set_payload_cached_bytes(snapshot.payload.usedBytes);
    response->set_payload_reserved_bytes(snapshot.payload.reservedBytes);
    response->set_payload_registered_files(snapshot.payload.entries);
    response->set_payload_active_reads(snapshot.payload.activeReaders);
    if (m_stream) {
        const auto transfers = m_stream->Snapshot();
        response->set_task_transfers(transfers.senders + transfers.receivers);
    }
    response->set_execution_accepted(snapshot.executions.accepted);
    response->set_execution_returned(snapshot.executions.returned);
    response->set_execution_drained(snapshot.executions.drained);
    response->set_unknown_execution_exits(snapshot.executions.unknownExits);
    if (m_observation) {
        response->set_outbound_rpc_tails(m_observation->outboundRpcTails ? m_observation->outboundRpcTails() : 0);
        if (m_observation->subscription) {
            const auto subscription = m_observation->subscription();
            response->set_subscription_transfers(subscription.liveTransfers);
            response->set_pending_result_confirmations(subscription.pendingConfirmations);
            response->set_fetching_task(subscription.fetching);
        }
    }
}
void PluginRuntimeRpc::CancelExecution(
    google::protobuf::RpcController*, const execution::v9::ExecutionControlRequest* request,
    execution::v9::ExecutionControlResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);
    response->set_protocol_version(9);
    const auto taskId =
        request && IsValidUuid(request->task_id()) ? std::optional<std::string>(request->task_id()) : std::nullopt;
    const auto reason = request ? protocol::v9::ReadExecutionCode(request->reason()) : std::nullopt;
    if (!taskId || !reason || request->protocol_version() != 9 ||
        request->expected_instance_id() != m_runtime.InstanceId()) {
        return;
    }
    response->set_accepted(m_runtime.Cancel(*taskId, *reason));
}
void PluginRuntimeRpc::QueryExecutionState(
    google::protobuf::RpcController*, const execution::v9::ExecutionControlRequest* request,
    execution::v9::ExecutionStateResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);
    response->set_protocol_version(9);
    const auto taskId =
        request && IsValidUuid(request->task_id()) ? std::optional<std::string>(request->task_id()) : std::nullopt;
    if (!taskId || request->protocol_version() != 9 || request->expected_instance_id() != m_runtime.InstanceId()) {
        return;
    }
    const auto state = m_runtime.Find(*taskId);
    response->set_known(state.has_value());
    if (state) {
        protocol::v9::WriteExecutionState(*state, response->mutable_state());
    }
}
}  // namespace dcp::plugin
