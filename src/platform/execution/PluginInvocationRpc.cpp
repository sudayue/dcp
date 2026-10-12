#include "PluginInvocationRpc.h"

#include <algorithm>
#include <utility>

#include <brpc/closure_guard.h>
#include <brpc/controller.h>

#include "NodeExecutionService.h"
#include "infra/identity/Uuid.h"
#include "transport/ExecutionCodec.h"

namespace dcp {
namespace {
using execution_contract::BoundExecution;
using execution_contract::ExecutionCode;
bool WriteOffer(
    const NodeExecutionService::Task& task, const std::string& nodeInstanceId, const std::string& pluginInstanceId,
    task::v9::FetchTaskResponse& response
)
{
    auto metadata = task.Metadata();
    const auto remaining =
        std::chrono::duration_cast<std::chrono::milliseconds>(task.Deadline() - std::chrono::steady_clock::now())
            .count();
    if (remaining <= 0) {
        return false;
    }
    metadata.remainingTimeoutMs = static_cast<std::uint64_t>(remaining);
    metadata.requesterInstanceId = nodeInstanceId;
    protocol::v9::WriteStreamAuthorization(metadata, pluginInstanceId, response.mutable_task());
    const auto* operation = FindPluginOperation(task.Target().descriptor.operations, metadata.selection.operation);
    response.set_output_encoding(protocol::v9::WritePayloadEncoding(operation->outputEncoding));
    return true;
}
}  // namespace

PluginInvocationRpc::PluginInvocationRpc(
    NodeExecutionService& tasks, std::string nodeInstanceId, std::size_t maxInputBytes,
    std::function<bool(const std::string&, const std::string&)> cancelChild, PrepareChildStream prepareChildStream,
    InputConnector connectInput
)
    : m_tasks(tasks)
    , m_nodeInstanceId(std::move(nodeInstanceId))
    , m_invocationRpc(
          m_nodeInstanceId, maxInputBytes,
          [&tasks](execution_contract::ExecutionAuthorization& metadata) { return tasks.AuthorizeExecution(metadata); }
      )
    , m_cancelChild(std::move(cancelChild))
    , m_maxInputBytes(maxInputBytes)
    , m_prepareChildStream(std::move(prepareChildStream))
    , m_connectInput(std::move(connectInput))
{
}

void PluginInvocationRpc::CloseStreams()
{
    m_relay.Close();
}
bool PluginInvocationRpc::WaitStreamsDrained(std::chrono::milliseconds timeout)
{
    return m_relay.WaitDrained(timeout);
}
void PluginInvocationRpc::InvokeChildStream(
    google::protobuf::RpcController* controller, const task_stream::v9::TaskStreamOpenRequest* request,
    task_stream::v9::TaskStreamOpenResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard completion(done);
    const auto receivedAt = std::chrono::steady_clock::now();
    response->Clear();
    response->set_protocol_version(9);
    std::shared_ptr<TaskRelay::Session> session;
    const auto failure = [](execution_contract::ExecutionCode code, std::string message) {
        return TaskReport{
            execution_contract::ExecutionFailure{
                code, {}, std::nullopt, execution_contract::ExecutionFact::kNotStarted
            },
            std::move(message)
        };
    };
    const auto reject = [&](TaskReport report) {
        if (session) {
            session->RejectHandshake(report);
        } else if (auto* stream = dynamic_cast<brpc::Controller*>(controller); stream && stream->has_remote_stream()) {
            const auto budget = request ? request->child().call().remaining_timeout_ms() : 1000;
            const auto remaining = std::max<std::uint64_t>(1, std::min<std::uint64_t>(budget, 120000));
            if (!m_relay.AcceptRejected(*stream, receivedAt + std::chrono::milliseconds(remaining))) {
                stream->SetFailed(brpc::EOVERCROWDED, "父节点子调用拒绝流容量已满");
                return;
            }
        }
        task_stream::v9::DeliveryOutcome encoded;
        protocol::v9::WriteTaskReport(
            "", {}, {}, {},
            {std::get<execution_contract::ExecutionFailure>(std::move(report.value)), std::move(report.message)},
            &encoded
        );
        *response->mutable_error() = std::move(*encoded.mutable_error());
    };
    try {
        auto* transport = dynamic_cast<brpc::Controller*>(controller);
        if (!transport || !request || request->protocol_version() != 9 || !m_prepareChildStream) {
            reject(failure(ExecutionCode::kUnavailable, "父节点子调用流能力未就绪"));
            return;
        }
        std::string error;
        auto metadata = protocol::v9::ReadChildMetadata(request->child(), m_maxInputBytes, error);
        if (!metadata) {
            reject(failure(ExecutionCode::kInvalidArgument, std::move(error)));
            return;
        }
        if (request->child().expected_instance_id() != m_nodeInstanceId ||
            metadata->expectedNodeInstanceId != m_nodeInstanceId ||
            metadata->requesterInstanceId != metadata->callerPluginInstanceId) {
            reject(failure(ExecutionCode::kInstanceMismatch, "父节点子调用流目的地或插件来源不符"));
            return;
        }
        if (auto rejected = m_tasks.PrepareChild(*metadata)) {
            // 尚未绑定或发送正文的子调用有未启动证明；这不表示父执行已经退出。
            auto rejectedFailure = std::get<execution_contract::ExecutionFailure>(std::move(rejected->value));
            rejectedFailure.fact = execution_contract::ExecutionFact::kNotStarted;
            reject({std::move(rejectedFailure), std::move(rejected->message)});
            return;
        }
        TaskStreamContext context;
        context.requestId = metadata->call.requestId;
        context.selection = metadata->call.selection;
        context.inputBytes = metadata->call.inputBytes;
        context.maxInputBytes = m_maxInputBytes;
        context.maxResultBytes = metadata->call.maxResultBytes;
        context.deadline = receivedAt + std::chrono::milliseconds(metadata->call.remainingTimeoutMs);
        auto prepared = m_prepareChildStream(*metadata, context);
        if (auto* rejected = std::get_if<TaskReport>(&prepared)) {
            reject(std::move(*rejected));
            return;
        }
        auto dispatch = std::get<TaskRelay::Dispatch>(std::move(prepared));
        context.classifyFailure = dispatch.classifyFailure;
        context.returned = dispatch.returned;
        session = m_relay.AcceptChild(*transport, context, [dispatch](TaskReport report) {
            if (dispatch.complete) {
                dispatch.complete(std::move(report));
            }
        });
        if (!session || !dispatch.open) {
            reject(failure(ExecutionCode::kUnavailable, "父节点子调用中转容量或派发端口不可用"));
            return;
        }
        if (auto rejected = dispatch.open(*session, context)) {
            if (dispatch.classifyFailure) {
                *rejected = dispatch.classifyFailure(std::move(*rejected));
            }
            reject(std::move(*rejected));
            return;
        }
        if (!session->ConfirmHandshake()) {
            reject(failure(ExecutionCode::kUnavailable, "父节点子调用两端确认前已关闭"));
            return;
        }
        const auto remaining =
            std::chrono::duration_cast<std::chrono::milliseconds>(context.deadline - std::chrono::steady_clock::now())
                .count();
        if (remaining <= 0) {
            reject(failure(ExecutionCode::kTimeout, "父节点子调用握手完成前已超期"));
            return;
        }
        response->mutable_selected_target()->set_plugin_id(context.selection.release.pluginId);
        response->mutable_selected_target()->set_exact_version(context.selection.release.version);
        response->mutable_selected_target()->set_package_digest(context.selection.release.packageDigest);
        response->mutable_selected_target()->set_operation(context.selection.operation);
        response->set_input_encoding(protocol::v9::WritePayloadEncoding(context.inputEncoding));
        response->set_output_encoding(protocol::v9::WritePayloadEncoding(context.outputEncoding));
        response->set_plugin_instance_id(context.pluginInstanceId);
        response->set_remaining_timeout_ms(static_cast<std::uint64_t>(remaining));
        response->set_accepted(true);
    } catch (...) {
        reject(failure(ExecutionCode::kInternal, "父节点子调用流握手发生异常"));
    }
}

void PluginInvocationRpc::AuthorizeExecution(
    google::protobuf::RpcController* controller, const task::v9::AuthorizeExecutionRequest* request,
    task::v9::AuthorizeExecutionResponse* response, google::protobuf::Closure* done
)
{
    m_invocationRpc.AuthorizeExecution(controller, request, response, done);
}

void PluginInvocationRpc::FetchTask(
    google::protobuf::RpcController* controller, const task::v9::FetchTaskRequest* request,
    task::v9::FetchTaskResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard completion(done);
    response->set_protocol_version(9);
    response->set_node_instance_id(m_nodeInstanceId);
    const auto fail = [&](execution_contract::ExecutionOutcome failure) {
        task_stream::v9::DeliveryOutcome encoded;
        protocol::v9::WriteTaskReport(
            "", {}, {}, {},
            {std::get<execution_contract::ExecutionFailure>(std::move(failure.value)), std::move(failure.message)},
            &encoded
        );
        *response->mutable_error() = encoded.error();
    };
    if (!request || request->protocol_version() != 9 || !IsValidUuid(request->plugin_instance_id()) ||
        !IsValidUuid(request->fetch_id()) || request->wait_timeout_ms() == 0 || request->wait_timeout_ms() > 30000 ||
        (!request->expected_node_instance_id().empty() && request->expected_node_instance_id() != m_nodeInstanceId)) {
        fail(execution_contract::ExecutionOutcome::Rejected(
            ExecutionCode::kInvalidArgument, "领取版本、实例或等待期限无效"
        ));
        return;
    }
    auto fetched = m_tasks.FetchTask(
        {request->plugin_endpoint(), request->plugin_instance_id()},
        std::chrono::steady_clock::now() + std::chrono::milliseconds(request->wait_timeout_ms()),
        [controller] { return controller && controller->IsCanceled(); }, request->fetch_id()
    );
    if (auto* failure = std::get_if<execution_contract::ExecutionOutcome>(&fetched)) {
        if (failure->Code() != ExecutionCode::kTimeout) {
            fail(std::move(*failure));
        }
        return;
    }
    const auto& task = std::get<std::shared_ptr<NodeExecutionService::Task>>(fetched);
    if (!WriteOffer(*task, m_nodeInstanceId, request->plugin_instance_id(), *response)) {
        m_tasks.CancelExecution(task->Metadata().binding.taskId, ExecutionCode::kTimeout);
        fail(execution_contract::ExecutionOutcome::Rejected(ExecutionCode::kTimeout, "领取时任务期限已到"));
        return;
    }
}

void PluginInvocationRpc::QueryTaskOffer(
    google::protobuf::RpcController*, const task::v9::FetchTaskRequest* request, task::v9::FetchTaskResponse* response,
    google::protobuf::Closure* done
)
{
    brpc::ClosureGuard completion(done);
    response->set_protocol_version(9);
    response->set_node_instance_id(m_nodeInstanceId);
    if (!request || request->protocol_version() != 9 || !IsValidUuid(request->fetch_id()) ||
        !IsValidUuid(request->plugin_instance_id()) ||
        (!request->expected_node_instance_id().empty() && request->expected_node_instance_id() != m_nodeInstanceId)) {
        response->mutable_error()->set_code(execution::v9::ExecutionError::INSTANCE_MISMATCH);
        response->mutable_error()->set_message("领取查询的关联或节点代次失配");
        return;
    }
    const node_execution::RuntimeToken plugin{request->plugin_endpoint(), request->plugin_instance_id()};
    bool fetchPending = false;
    auto task = m_tasks.QueryTaskOffer(plugin, request->fetch_id(), &fetchPending);
    if (task) {
        WriteOffer(**task, m_nodeInstanceId, request->plugin_instance_id(), *response);
    } else {
        response->set_fetch_pending(fetchPending);
    }
}

void PluginInvocationRpc::FetchTaskStream(
    google::protobuf::RpcController* controller, const task_stream::v9::TaskStreamOpenRequest* request,
    task_stream::v9::TaskStreamOpenResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard completion(done);
    response->set_protocol_version(9);
    auto* transport = dynamic_cast<brpc::Controller*>(controller);
    std::string error;
    auto metadata =
        request ? protocol::v9::ReadStreamAuthorization(request->invocation(), m_maxInputBytes, error) : std::nullopt;
    if (!transport || !request || request->protocol_version() != 9 || !metadata || !m_connectInput ||
        request->invocation().expected_instance_id() != m_nodeInstanceId ||
        metadata->requesterInstanceId != metadata->binding.pluginInstanceId) {
        if (controller) {
            controller->SetFailed("领取输入的协议、实例或连接能力非法");
        }
        return;
    }
    const auto expected = m_tasks.QueryTask(metadata->binding.taskId, metadata->requesterInstanceId);
    if (!expected || expected->selection != metadata->selection || expected->inputBytes != metadata->inputBytes ||
        expected->requestId != metadata->requestId || expected->maxResultBytes != metadata->maxResultBytes ||
        expected->inputEncoding != metadata->inputEncoding ||
        metadata->binding.controlInstanceId != expected->binding.controlInstanceId ||
        metadata->binding.nodeInstanceId != m_nodeInstanceId ||
        metadata->binding.rootTaskId != expected->binding.rootTaskId ||
        !m_connectInput(metadata->binding.taskId, metadata->requesterInstanceId, *transport)) {
        controller->SetFailed("输入连接已消费、绑定失配或任务已关闭");
        return;
    }
    response->set_accepted(true);
}

void PluginInvocationRpc::ReportTaskResult(
    google::protobuf::RpcController*, const task::v9::ReportTaskResultRequest* request,
    execution::v9::ExecutionControlResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard completion(done);
    response->set_protocol_version(9);
    if (!request || request->protocol_version() != 9 || request->expected_node_instance_id() != m_nodeInstanceId ||
        !IsValidUuid(request->task_id()) || !IsValidUuid(request->plugin_instance_id())) {
        return;
    }
    const auto metadata = m_tasks.QueryTask(request->task_id(), request->plugin_instance_id());
    if (!metadata) {
        return;
    }
    // 成功结果由调用方完整校验后确认；该 RPC 只确认既有结果元数据，不再次发送正文。
    const auto& outcome = request->outcome();
    auto encoding = outcome.has_delivered() ? protocol::v9::ReadPayloadEncoding(outcome.delivered().encoding())
                                            : std::optional<PayloadEncoding>{PayloadEncoding::kUnspecified};
    if (!encoding) {
        return;
    }
    auto readStatus = protocol::v9::TaskReportReadStatus::kInvalid;
    auto report = protocol::v9::ReadTaskReport(
        outcome, metadata->requestId, metadata->selection, *encoding, metadata->maxResultBytes, &readStatus
    );
    if (readStatus != protocol::v9::TaskReportReadStatus::kValid) {
        return;
    }
    response->set_accepted(m_tasks.ReportTaskResult(request->task_id(), request->plugin_instance_id(), report));
}

void PluginInvocationRpc::QueryTaskDelivery(
    google::protobuf::RpcController*, const task::v9::QueryTaskDeliveryRequest* request,
    task::v9::QueryTaskDeliveryResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard completion(done);
    response->set_protocol_version(9);
    if (!request || request->protocol_version() != 9 || request->expected_node_instance_id() != m_nodeInstanceId ||
        !IsValidUuid(request->task_id()) || !IsValidUuid(request->plugin_instance_id())) {
        return;
    }
    bool executionAuthorized = false;
    const auto state = m_tasks.QueryDelivery(request->task_id(), request->plugin_instance_id(), &executionAuthorized);
    if (!state) {
        return;
    }
    using State = NodeExecutionService::TaskDeliveryState;
    switch (*state) {
        case State::kPrepared:
            response->set_state(task::v9::PREPARED);
            break;
        case State::kQueued:
            response->set_state(task::v9::QUEUED);
            break;
        case State::kOffered:
            response->set_state(task::v9::OFFERED);
            break;
        case State::kReceiving:
            response->set_state(task::v9::RECEIVING);
            break;
        case State::kInputReady:
            response->set_state(task::v9::INPUT_READY);
            break;
        case State::kAuthorized:
            response->set_state(task::v9::AUTHORIZED);
            break;
        case State::kReported:
            response->set_state(task::v9::RESULT_CONFIRMED);
            break;
        case State::kResultReceived:
            response->set_state(task::v9::RESULT_RECEIVED);
            break;
        case State::kCancelled:
            response->set_state(task::v9::DELIVERY_CANCELLED);
            break;
    }
    response->set_found(true);
    response->set_execution_authorized(executionAuthorized);
}

void PluginInvocationRpc::ReportExecutionState(
    google::protobuf::RpcController*, const execution::v9::ExecutionStateReport* request,
    execution::v9::ExecutionControlResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);
    response->set_protocol_version(9);
    const auto state = request ? protocol::v9::ReadExecutionState(request->state()) : std::nullopt;
    if (!state || !IsValidUuid(request->reporter_instance_id()) || request->protocol_version() != 9 ||
        request->expected_instance_id() != m_nodeInstanceId) {
        return;
    }
    response->set_accepted(m_tasks.ReportExecutionState(*state, request->reporter_instance_id()));
}

void PluginInvocationRpc::CancelChild(
    google::protobuf::RpcController*, const task::v9::CancelChildRequest* request,
    execution::v9::ExecutionControlResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);
    response->set_protocol_version(9);
    const auto taskId = request && IsValidUuid(request->caller_task_id())
                            ? std::optional<std::string>(request->caller_task_id())
                            : std::nullopt;
    if (!taskId || !IsValidUuid(request->requester_instance_id()) || request->protocol_version() != 9 ||
        request->expected_instance_id() != m_nodeInstanceId ||
        m_tasks.ValidateCaller(*taskId, request->requester_instance_id()) || !m_cancelChild) {
        return;
    }
    response->set_accepted(m_cancelChild(*taskId, request->child_request_id()));
}

}  // namespace dcp
