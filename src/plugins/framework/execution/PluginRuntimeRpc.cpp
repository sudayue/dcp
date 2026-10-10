
#include "PluginRuntimeRpc.h"

#include <chrono>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <utility>

#include <brpc/closure_guard.h>

#include "PluginRuntime.h"
#include "infra/identity/Uuid.h"
#include "transport/ExecutionV6Codec.h"

namespace dcp::plugin {
namespace {
using execution_contract::ExecutionCode;
using execution_contract::ExecutionOutcome;

/** @brief RPC 原消息及回复持续到调用捕获析构；业务结果已由统一入口确定。 */
struct Reply
{
    std::shared_ptr<RuntimeAdmissionLease> wireInputLease;
    google::protobuf::RpcController* controller = nullptr;
    execution::v6::ExecuteResponse* response = nullptr;
    google::protobuf::Closure* done = nullptr;
    std::string requestId;
    PluginSelection selected;
    PayloadSchema outputSchema;
    std::string instanceId;
    std::mutex mutex;
    bool completed = false;
    ~Reply() { brpc::ClosureGuard guard(done); }

    void Complete(ExecutionOutcome outcome)
    {
        google::protobuf::Closure* completion;
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (completed) {
                return;
            }
            completed = true;
            completion = std::exchange(done, nullptr);
        }
        brpc::ClosureGuard guard(completion);
        try {
            protocol::v6::WriteOutcome(requestId, selected, outputSchema, instanceId, std::move(outcome), response);
        } catch (...) {
            if (controller) {
                controller->SetFailed("无法写入插件执行响应");
            }
        }
    }
};
void Reject(
    const execution::v6::ExecuteRequest* request, execution::v6::ExecuteResponse* response, ExecutionCode code,
    std::string message
)
{
    protocol::v6::WriteOutcome(
        request ? request->request_id() : "", {}, {}, {}, ExecutionOutcome::Rejected(code, std::move(message)), response
    );
}
}  // namespace

PluginRuntimeRpc::PluginRuntimeRpc(PluginRuntime& runtime)
    : m_runtime(runtime)
{
}
void PluginRuntimeRpc::ConfigureObservation(PluginRuntimeObservation observation)
{
    if (m_observation) {
        throw std::logic_error("插件观测端口只能在监听启动前装配一次");
    }
    m_observation = std::move(observation);
}
void PluginRuntimeRpc::Probe(
    google::protobuf::RpcController* controller, const v6::ProbeRequest* request, v6::ProbeResponse* response,
    google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);
    if (!request || request->protocol_version() != protocol::v6::kExecutionProtocolVersion) {
        if (controller) {
            controller->SetFailed("插件 Probe 协议不兼容或 Runtime 不可用");
        }
        return;
    }
    response->Clear();
    protocol::v6::WriteAdvertisement(m_runtime.Advertisement(), response->mutable_plugin());
    response->set_instance_id(m_runtime.InstanceId());
    response->set_instance_name(m_runtime.InstanceName());
    response->set_protocol_version(protocol::v6::kExecutionProtocolVersion);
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
    response->set_data_stored_bytes(snapshot.data.storage.usedBytes);
    response->set_data_objects(snapshot.data.objects);
    response->set_data_leases(snapshot.data.leases);
    response->set_execution_accepted(snapshot.executions.accepted);
    response->set_execution_returned(snapshot.executions.returned);
    response->set_execution_drained(snapshot.executions.drained);
    response->set_unknown_execution_exits(snapshot.executions.unknownExits);
    if (m_observation) {
        response->set_outbound_rpc_tails(m_observation->outboundRpcTails ? m_observation->outboundRpcTails() : 0);
        response->set_data_server_transfers(
            m_observation->dataServerTransfers ? m_observation->dataServerTransfers() : 0
        );
        response->set_data_client_transfers(
            m_observation->dataClientTransfers ? m_observation->dataClientTransfers() : 0
        );
    }
}
void PluginRuntimeRpc::Execute(
    google::protobuf::RpcController* controller, const execution::v6::ExecuteRequest* request,
    execution::v6::ExecuteResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);
    const auto receivedAt = std::chrono::steady_clock::now();
    if (!request) {
        Reject(request, response, ExecutionCode::kInvalidArgument, "插件执行请求为空");
        return;
    }
    auto reply = std::make_shared<Reply>();
    try {
        // 原线协议输入与解码后的拥有副本分别预留；本预留覆盖 RPC 捕获的完整尾部。
        reply->wireInputLease = m_runtime.AcquireWireInput(request->input().inline_payload().data().size());
        if (!reply->wireInputLease) {
            Reject(request, response, ExecutionCode::kUnavailable, "插件线协议输入容量不足或正在停止");
            return;
        }
        std::string error;
        auto invocation =
            protocol::v6::ReadInvocation(*request, m_runtime.Advertisement().definition.limits.maxInputBytes, error);
        if (!invocation) {
            Reject(request, response, ExecutionCode::kInvalidArgument, std::move(error));
            return;
        }
        reply->controller = controller;
        reply->response = response;
        reply->requestId = invocation->request.requestId;
        reply->selected = execution_contract::MakePluginSelection(*invocation);
        const auto* operation =
            FindPluginOperation(m_runtime.Advertisement().definition.operations, reply->selected.operation);
        if (operation) {
            reply->outputSchema = operation->output;
        }
        reply->instanceId = m_runtime.InstanceId();
        reply->done = guard.release();
        const auto deadline = receivedAt + std::chrono::milliseconds(invocation->remainingTimeoutMs);
        m_runtime.Execute(
            request->expected_instance_id(), std::move(*invocation), deadline,
            [reply](ExecutionOutcome result) { reply->Complete(std::move(result)); }
        );
    } catch (...) {
        if (reply->done) {
            reply->Complete(ExecutionOutcome::Rejected(ExecutionCode::kInternal, "插件协议适配边界发生异常"));
        } else {
            Reject(request, response, ExecutionCode::kInternal, "插件协议适配边界发生异常");
        }
    }
}
void PluginRuntimeRpc::CancelExecution(
    google::protobuf::RpcController*, const execution::v6::ExecutionControlRequest* request,
    execution::v6::ExecutionControlResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);
    response->set_protocol_version(6);
    const auto taskId =
        request && IsValidUuid(request->task_id()) ? std::optional<std::string>(request->task_id()) : std::nullopt;
    const auto reason = request ? protocol::v6::ReadExecutionCode(request->reason()) : std::nullopt;
    if (!taskId || !reason || request->protocol_version() != 6 ||
        request->expected_instance_id() != m_runtime.InstanceId()) {
        return;
    }
    response->set_accepted(m_runtime.Cancel(*taskId, *reason));
}
void PluginRuntimeRpc::QueryExecutionState(
    google::protobuf::RpcController*, const execution::v6::ExecutionControlRequest* request,
    execution::v6::ExecutionStateResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);
    response->set_protocol_version(6);
    const auto taskId =
        request && IsValidUuid(request->task_id()) ? std::optional<std::string>(request->task_id()) : std::nullopt;
    if (!taskId || request->protocol_version() != 6 || request->expected_instance_id() != m_runtime.InstanceId()) {
        return;
    }
    const auto state = m_runtime.Find(*taskId);
    response->set_known(state.has_value());
    if (state) {
        protocol::v6::WriteExecutionState(*state, response->mutable_state());
    }
}
}  // namespace dcp::plugin
