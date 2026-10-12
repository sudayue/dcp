
#include "PluginRuntimeRpc.h"

#include <algorithm>
#include <chrono>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <utility>

#include <brpc/closure_guard.h>
#include <brpc/controller.h>

#include "PluginRuntime.h"
#include "infra/identity/Uuid.h"
#include "transport/ExecutionCodec.h"

namespace dcp::plugin {
namespace {
using execution_contract::ExecutionCode;
using execution_contract::ExecutionOutcome;

/** @brief RPC 原消息及回复持续到调用捕获析构；业务结果已由统一入口确定。 */
struct Reply
{
    std::shared_ptr<RuntimeAdmissionLease> wireInputLease;
    google::protobuf::RpcController* controller = nullptr;
    execution::v8::ExecuteResponse* response = nullptr;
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
            protocol::v8::WriteOutcome(requestId, selected, outputSchema, instanceId, std::move(outcome), response);
        } catch (...) {
            if (controller) {
                controller->SetFailed("无法写入插件执行响应");
            }
        }
    }
};
void Reject(
    const execution::v8::ExecuteRequest* request, execution::v8::ExecuteResponse* response, ExecutionCode code,
    std::string message
)
{
    protocol::v8::WriteOutcome(
        request ? request->request_id() : "", {}, {}, {}, ExecutionOutcome::Rejected(code, std::move(message)), response
    );
}
}  // namespace

PluginRuntimeRpc::PluginRuntimeRpc(PluginRuntime& runtime)
    : m_runtime(runtime)
    , m_rejectedStreams(TaskRelayOptions{runtime.Advertisement().capabilities.maxLiveSessions})
{
}
PluginRuntimeRpc::PluginRuntimeRpc(PluginRuntime& runtime, TaskStreamOptions options)
    : PluginRuntimeRpc(runtime, std::make_shared<TaskStream>(std::move(options)))
{
}
PluginRuntimeRpc::PluginRuntimeRpc(PluginRuntime& runtime, std::shared_ptr<TaskStream> streams)
    : m_runtime(runtime)
    , m_stream(std::move(streams))
    , m_rejectedStreams(TaskRelayOptions{runtime.Advertisement().capabilities.maxLiveSessions})
{
    if (!m_stream) {
        throw std::invalid_argument("共用任务流不能缺失");
    }
}
void PluginRuntimeRpc::CloseStreams()
{
    m_rejectedStreams.Close();
    if (m_stream) {
        m_stream->Close();
    }
}
bool PluginRuntimeRpc::WaitStreamsDrained(std::chrono::milliseconds timeout)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    const bool rejected = m_rejectedStreams.WaitDrained(timeout);
    const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::max(deadline - std::chrono::steady_clock::now(), std::chrono::steady_clock::duration::zero())
    );
    return (!m_stream || m_stream->WaitDrained(remaining)) && rejected;
}
void PluginRuntimeRpc::ExecuteStream(
    google::protobuf::RpcController* controller, const task_stream::v8::TaskStreamOpenRequest* request,
    task_stream::v8::TaskStreamOpenResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard completion(done);
    const auto receivedAt = std::chrono::steady_clock::now();
    response->Clear();
    response->set_protocol_version(8);
    const auto reject = [&](ExecutionOutcome failure) {
        if (auto* stream = dynamic_cast<brpc::Controller*>(controller); stream && stream->has_remote_stream()) {
            const auto remaining =
                request ? std::min<std::uint64_t>(request->invocation().call().remaining_timeout_ms(), 120000) : 1000;
            if (!m_rejectedStreams.AcceptRejected(
                    *stream, receivedAt + std::chrono::milliseconds(std::max<std::uint64_t>(1, remaining))
                )) {
                stream->SetFailed(brpc::EOVERCROWDED, "拒绝握手的流容量已满");
                return;
            }
        }
        task_stream::v8::DeliveryOutcome encoded;
        const TaskReport report{
            std::get<execution_contract::ExecutionFailure>(std::move(failure.value)), std::move(failure.message)
        };
        protocol::v8::WriteTaskReport("", {}, {}, {}, report, &encoded);
        *response->mutable_error() = std::move(*encoded.mutable_error());
    };
    try {
        auto* transport = dynamic_cast<brpc::Controller*>(controller);
        if (!transport || !m_stream || !request || request->protocol_version() != 8) {
            reject(ExecutionOutcome::Rejected(ExecutionCode::kInvalidArgument, "流握手协议、通信能力或请求无效"));
            return;
        }
        std::string error;
        auto metadata = protocol::v8::ReadStreamAuthorization(
            request->invocation(), m_runtime.Advertisement().definition.limits.maxInputBytes, error
        );
        if (!metadata) {
            reject(ExecutionOutcome::Rejected(ExecutionCode::kInvalidArgument, std::move(error)));
            return;
        }
        if (request->invocation().expected_instance_id() != m_runtime.InstanceId() ||
            metadata->requesterInstanceId != metadata->binding.nodeInstanceId) {
            reject(ExecutionOutcome::Rejected(ExecutionCode::kInstanceMismatch, "流握手目的插件或来源节点实例不符"));
            return;
        }
        const auto deadline = receivedAt + std::chrono::milliseconds(metadata->remainingTimeoutMs);
        auto prepared = m_runtime.PrepareTask(*metadata, deadline);
        if (auto* failure = std::get_if<TaskOutcome>(&prepared)) {
            reject(
                {std::get<execution_contract::ExecutionFailure>(std::move(failure->value)), std::move(failure->message)}
            );
            return;
        }
        auto task = std::get<std::shared_ptr<PluginRuntime::Task>>(std::move(prepared));
        const auto* operation =
            FindPluginOperation(m_runtime.Advertisement().definition.operations, metadata->selection.operation);
        TaskStreamContext context;
        context.requestId = metadata->requestId;
        context.selection = metadata->selection;
        context.outputSchema = operation->output;
        context.pluginInstanceId = m_runtime.InstanceId();
        context.inputBytes = metadata->inputBytes;
        context.maxInputBytes = metadata->inputBytes ? metadata->inputBytes : 1;
        context.maxResultBytes = metadata->maxResultBytes;
        context.deadline = task->Deadline();
        auto session = m_stream->Accept(*transport, std::move(context), [task](TaskRequest input, TaskDone finished) {
            task->Execute(std::move(input.input), std::move(finished));
        });
        if (!session) {
            reject(ExecutionOutcome::Rejected(ExecutionCode::kUnavailable, "流会话容量不足或无法接受握手"));
            return;
        }
        response->set_accepted(true);
    } catch (...) {
        reject(ExecutionOutcome::Rejected(ExecutionCode::kInternal, "插件流握手发生异常"));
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
    google::protobuf::RpcController* controller, const v8::ProbeRequest* request, v8::ProbeResponse* response,
    google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);
    if (!request || request->protocol_version() != protocol::v8::kExecutionProtocolVersion) {
        if (controller) {
            controller->SetFailed("插件 Probe 协议不兼容或 Runtime 不可用");
        }
        return;
    }
    response->Clear();
    protocol::v8::WriteAdvertisement(m_runtime.Advertisement(), response->mutable_plugin());
    response->set_instance_id(m_runtime.InstanceId());
    response->set_instance_name(m_runtime.InstanceName());
    response->set_protocol_version(protocol::v8::kExecutionProtocolVersion);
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
    response->set_payload_active_reads(snapshot.payload.activeDownloads);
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
    }
}
void PluginRuntimeRpc::Execute(
    google::protobuf::RpcController* controller, const execution::v8::ExecuteRequest* request,
    execution::v8::ExecuteResponse* response, google::protobuf::Closure* done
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
            protocol::v8::ReadInvocation(*request, m_runtime.Advertisement().definition.limits.maxInputBytes, error);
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
    google::protobuf::RpcController*, const execution::v8::ExecutionControlRequest* request,
    execution::v8::ExecutionControlResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);
    response->set_protocol_version(8);
    const auto taskId =
        request && IsValidUuid(request->task_id()) ? std::optional<std::string>(request->task_id()) : std::nullopt;
    const auto reason = request ? protocol::v8::ReadExecutionCode(request->reason()) : std::nullopt;
    if (!taskId || !reason || request->protocol_version() != 8 ||
        request->expected_instance_id() != m_runtime.InstanceId()) {
        return;
    }
    response->set_accepted(m_runtime.Cancel(*taskId, *reason));
}
void PluginRuntimeRpc::QueryExecutionState(
    google::protobuf::RpcController*, const execution::v8::ExecutionControlRequest* request,
    execution::v8::ExecutionStateResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);
    response->set_protocol_version(8);
    const auto taskId =
        request && IsValidUuid(request->task_id()) ? std::optional<std::string>(request->task_id()) : std::nullopt;
    if (!taskId || request->protocol_version() != 8 || request->expected_instance_id() != m_runtime.InstanceId()) {
        return;
    }
    const auto state = m_runtime.Find(*taskId);
    response->set_known(state.has_value());
    if (state) {
        protocol::v8::WriteExecutionState(*state, response->mutable_state());
    }
}
}  // namespace dcp::plugin
