#include "PluginInvocationRpc.h"

#include <algorithm>
#include <utility>

#include <brpc/closure_guard.h>
#include <brpc/controller.h>
#include <brpc/server.h>

#include "NodeExecutionService.h"
#include "contracts/ValueFormat.h"
#include "infra/identity/Uuid.h"
#include "transport/ExecutionCodec.h"

namespace dcp {
bool PluginInvocationRpc::RegisterServices(brpc::Server& server, bool registerSharedTaskServices)
{
    if (server.AddService(static_cast<task::v12::PluginTaskService*>(this), brpc::SERVER_DOESNT_OWN_SERVICE) != 0) {
        return false;
    }
    return !registerSharedTaskServices ||
           (server.AddService(static_cast<workflow::v12::WorkflowService*>(this), brpc::SERVER_DOESNT_OWN_SERVICE) ==
                0 &&
            server.AddService(
                static_cast<execution::v12::ExecutionReportService*>(this), brpc::SERVER_DOESNT_OWN_SERVICE
            ) == 0);
}

namespace {
using execution_contract::ExecutionCode;
bool WriteOffer(
    const NodeExecutionService::Task& task, const std::string&, const std::string&,
    task::v12::FetchTaskResponse& response
)
{
    auto metadata = task.Metadata();
    const auto remaining =
        std::chrono::duration_cast<std::chrono::milliseconds>(task.Deadline() - std::chrono::steady_clock::now())
            .count();
    if (remaining <= 0) {
        return false;
    }
    protocol::v12::WriteAssignment(metadata, task.Deadline(), response.mutable_task());
    return true;
}
}  // namespace

PluginInvocationRpc::PluginInvocationRpc(
    NodeExecutionService& tasks, std::string nodeInstanceId, std::size_t maxInputSize,
    std::function<bool(const std::string&, const std::string&)> cancelChild, PrepareChildStream prepareChildStream,
    InputConnector connectInput
)
    : m_tasks(tasks)
    , m_nodeInstanceId(std::move(nodeInstanceId))
    , m_cancelChild(std::move(cancelChild))
    , m_maxInputSize(maxInputSize)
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
    google::protobuf::RpcController* controller, const workflow::v12::ChildTaskHeader* request,
    workflow::v12::ChildTaskResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard completion(done);
    const auto receivedAt = std::chrono::steady_clock::now();
    response->Clear();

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
            const auto budget = request ? request->remaining_timeout() : 1000;
            const auto remaining = std::max<std::uint64_t>(1, std::min<std::uint64_t>(budget, 120000));
            if (!m_relay.AcceptRejected(*stream, receivedAt + std::chrono::milliseconds(remaining))) {
                stream->SetFailed(brpc::EOVERCROWDED, "父节点子调用拒绝流容量已满");
                return;
            }
        }
        protocol::v12::WriteExecutionError(
            std::get<execution_contract::ExecutionFailure>(report.value), std::move(report.message),
            response->mutable_error()
        );
    };
    try {
        auto* transport = dynamic_cast<brpc::Controller*>(controller);
        if (!transport || !request || !m_prepareChildStream) {
            reject(failure(ExecutionCode::kUnavailable, "父节点子调用流能力未就绪"));
            return;
        }
        std::string error;
        auto metadata = protocol::v12::ReadChildMetadata(*request, m_maxInputSize, receivedAt, error);
        if (!metadata) {
            reject(failure(ExecutionCode::kInvalidArgument, std::move(error)));
            return;
        }
        if (request->expected_instance_id() != m_nodeInstanceId ||
            metadata->caller.nodeInstanceId != m_nodeInstanceId ||
            request->requester_instance_id() != metadata->caller.pluginInstanceId) {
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
        auto prepared = m_prepareChildStream(std::move(*metadata));
        if (auto* rejected = std::get_if<TaskReport>(&prepared)) {
            reject(std::move(*rejected));
            return;
        }
        auto dispatch = std::get<TaskRelay::Dispatch>(std::move(prepared));
        if (const auto* bound = std::get_if<TaskStreamContract>(&dispatch.contract)) {
            session = m_relay.Accept(*transport, *bound, dispatch.callbacks);
        } else {
            session = m_relay.AcceptChild(
                *transport, std::get<TaskStreamChildRequest>(dispatch.contract), dispatch.callbacks
            );
        }
        if (!session || !dispatch.open) {
            reject(failure(ExecutionCode::kUnavailable, "父节点子调用中转容量或派发端口不可用"));
            return;
        }
        auto opened = dispatch.open(*session);
        if (auto* rejected = std::get_if<TaskReport>(&opened)) {
            if (dispatch.callbacks.classifyFailure) {
                *rejected = dispatch.callbacks.classifyFailure(std::move(*rejected));
            }
            reject(std::move(*rejected));
            return;
        }
        auto contract = std::get<TaskStreamContract>(std::move(opened));
        if (!session->BindContract(contract) || !session->ConfirmHandshake()) {
            reject(failure(ExecutionCode::kUnavailable, "父节点子调用合同绑定或两端确认失败"));
            return;
        }
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
                                   contract.request.deadline - std::chrono::steady_clock::now()
        )
                                   .count();
        if (remaining <= 0) {
            reject(failure(ExecutionCode::kTimeout, "父节点子调用握手完成前已超期"));
            return;
        }
        response->mutable_selected()->mutable_target()->set_plugin_id(contract.selection.release.pluginId);
        response->mutable_selected()->mutable_target()->set_exact_version(contract.selection.release.version);
        response->mutable_selected()->mutable_target()->set_package_digest(contract.selection.release.packageDigest);
        response->mutable_selected()->mutable_target()->set_operation(contract.selection.operation);
        response->mutable_selected()->set_input_encoding(protocol::v12::WritePayloadEncoding(contract.inputEncoding));
        response->mutable_selected()->set_output_encoding(protocol::v12::WritePayloadEncoding(contract.outputEncoding));
        response->mutable_selected()->set_plugin_instance_id(contract.pluginInstanceId);
        response->mutable_selected()->set_remaining_timeout(static_cast<std::uint64_t>(remaining));
        response->mutable_selected()->set_max_result_size(contract.request.maxResultSize);
    } catch (...) {
        reject(failure(ExecutionCode::kInternal, "父节点子调用流握手发生异常"));
    }
}

void PluginInvocationRpc::ClaimExecution(
    google::protobuf::RpcController*, const task::v12::TaskReference* request, task::v12::BoundTaskResponse* response,
    google::protobuf::Closure* done
)
{
    brpc::ClosureGuard completion(done);
    response->Clear();
    if (!request || request->expected_node_instance_id() != m_nodeInstanceId || !IsValidUuid(request->task_id()) ||
        !IsValidUuid(request->plugin_instance_id())) {
        protocol::v12::WriteExecutionError(
            execution_contract::ExecutionFailure::Create(ExecutionCode::kInvalidArgument), "执行引用或节点代次非法",
            response->mutable_error()
        );
        return;
    }
    auto deadline = std::chrono::steady_clock::time_point::max();
    const execution_contract::ExecutionReference reference{
        request->task_id(), request->plugin_instance_id(), request->expected_node_instance_id()
    };
    if (auto failure = m_tasks.ClaimExecution(reference, deadline)) {
        protocol::v12::WriteExecutionError(
            std::get<execution_contract::ExecutionFailure>(failure->value), failure->message, response->mutable_error()
        );
        return;
    }
    const auto remaining =
        std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count();
    if (remaining <= 0) {
        protocol::v12::WriteExecutionError(
            execution_contract::ExecutionFailure::Create(ExecutionCode::kTimeout), "执行授权返回前期限已到",
            response->mutable_error()
        );
        return;
    }
    response->set_remaining_timeout(static_cast<std::uint64_t>(remaining));
}

void PluginInvocationRpc::FetchTask(
    google::protobuf::RpcController* controller, const task::v12::FetchTaskRequest* request,
    task::v12::FetchTaskResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard completion(done);

    response->set_node_instance_id(m_nodeInstanceId);
    const auto fail = [&](execution_contract::ExecutionOutcome failure) {
        protocol::v12::WriteExecutionError(
            std::get<execution_contract::ExecutionFailure>(failure.value), std::move(failure.message),
            response->mutable_error()
        );
    };
    if (!request || !IsValidUuid(request->plugin_instance_id()) || !IsValidUuid(request->fetch_id()) ||
        request->wait_timeout() == 0 || request->wait_timeout() > 30000 ||
        (!request->expected_node_instance_id().empty() && request->expected_node_instance_id() != m_nodeInstanceId)) {
        fail(execution_contract::ExecutionOutcome::Rejected(
            ExecutionCode::kInvalidArgument, "领取版本、实例或等待期限无效"
        ));
        return;
    }
    auto fetched = m_tasks.FetchTask(
        {request->plugin_endpoint(), request->plugin_instance_id()},
        std::chrono::steady_clock::now() + std::chrono::milliseconds(request->wait_timeout()),
        [controller] { return controller && controller->IsCanceled(); }, request->fetch_id()
    );
    if (auto* failure = std::get_if<execution_contract::ExecutionOutcome>(&fetched)) {
        if (failure->Code() != ExecutionCode::kTimeout) {
            fail(std::move(*failure));
        } else {
            response->set_no_task(true);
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
    google::protobuf::RpcController*, const task::v12::QueryTaskOfferRequest* request,
    task::v12::FetchTaskResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard completion(done);

    response->set_node_instance_id(m_nodeInstanceId);
    if (!request || !IsValidUuid(request->fetch_id()) || !IsValidUuid(request->plugin_instance_id()) ||
        (!request->expected_node_instance_id().empty() && request->expected_node_instance_id() != m_nodeInstanceId)) {
        response->mutable_error()->set_code(execution::v12::ExecutionError::INSTANCE_MISMATCH);
        response->mutable_error()->set_message("领取查询的关联或节点代次失配");
        return;
    }
    const node_execution::RuntimeToken plugin{request->plugin_endpoint(), request->plugin_instance_id()};
    bool fetchPending = false;
    auto task = m_tasks.QueryTaskOffer(plugin, request->fetch_id(), &fetchPending);
    if (task) {
        WriteOffer(**task, m_nodeInstanceId, request->plugin_instance_id(), *response);
    } else {
        if (fetchPending) {
            response->set_fetch_pending(true);
        } else {
            response->set_no_task(true);
        }
    }
}

void PluginInvocationRpc::FetchTaskStream(
    google::protobuf::RpcController* controller, const task::v12::TaskReference* request,
    task::v12::BoundTaskResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard completion(done);
    auto* transport = dynamic_cast<brpc::Controller*>(controller);
    if (!transport || !request || request->expected_node_instance_id() != m_nodeInstanceId ||
        !IsValidUuid(request->task_id()) || !IsValidUuid(request->plugin_instance_id()) || !m_connectInput) {
        controller->SetFailed("输入连接的任务引用或节点代次非法");
        return;
    }
    const auto deadline = m_connectInput(request->task_id(), request->plugin_instance_id(), *transport);
    if (!deadline) {
        controller->SetFailed("输入连接已消费、实例失配或任务已关闭");
        return;
    }
    const auto remaining =
        std::chrono::duration_cast<std::chrono::milliseconds>(*deadline - std::chrono::steady_clock::now()).count();
    if (remaining <= 0) {
        controller->SetFailed("输入连接期间任务期限已到");
        return;
    }
    response->set_remaining_timeout(static_cast<std::uint64_t>(remaining));
}

void PluginInvocationRpc::ReportTaskResult(
    google::protobuf::RpcController*, const task::v12::ReportTaskResultRequest* request,
    execution::v12::ExecutionControlResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard completion(done);

    if (!request || request->expected_node_instance_id() != m_nodeInstanceId || !IsValidUuid(request->task_id()) ||
        !IsValidUuid(request->plugin_instance_id())) {
        return;
    }
    const auto metadata = m_tasks.QueryTask(request->task_id(), request->plugin_instance_id());
    if (!metadata) {
        return;
    }
    // 成功结果由调用方完整校验后确认；该 RPC 只确认既有结果元数据，不再次发送正文。
    const auto& outcome = request->outcome();
    auto encoding = outcome.has_delivered() ? protocol::v12::ReadPayloadEncoding(outcome.delivered().encoding())
                                            : std::optional<PayloadEncoding>{PayloadEncoding::kUnspecified};
    if (!encoding) {
        return;
    }
    auto readStatus = protocol::v12::TaskReportReadStatus::kInvalid;
    auto report = protocol::v12::ReadTaskReport(
        outcome, metadata->requestId, metadata->selection, *encoding, metadata->maxResultSize, &readStatus
    );
    if (readStatus != protocol::v12::TaskReportReadStatus::kValid) {
        return;
    }
    response->set_accepted(m_tasks.ReportTaskResult(request->task_id(), request->plugin_instance_id(), report));
}

void PluginInvocationRpc::QueryTaskDelivery(
    google::protobuf::RpcController*, const task::v12::QueryTaskDeliveryRequest* request,
    task::v12::QueryTaskDeliveryResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard completion(done);

    if (!request || !IsValidUuid(request->task_id()) || !IsValidUuid(request->plugin_instance_id()) ||
        !IsValidUuid(request->expected_node_instance_id())) {
        protocol::v12::WriteExecutionError(
            {ExecutionCode::kInvalidArgument, {}, {}, execution_contract::ExecutionFact::kMayContinue},
            "投递查询缺少合法任务或实例 UUID", response->mutable_error()
        );
        return;
    }
    if (request->expected_node_instance_id() != m_nodeInstanceId) {
        protocol::v12::WriteExecutionError(
            {ExecutionCode::kInstanceMismatch, {}, {}, execution_contract::ExecutionFact::kMayContinue},
            "投递查询的接收节点实例不匹配", response->mutable_error()
        );
        return;
    }

    const auto state = m_tasks.QueryDelivery(request->task_id(), request->plugin_instance_id());
    if (!state) {
        response->set_state(task::v12::UNKNOWN);
        return;
    }
    using State = NodeExecutionService::TaskDeliveryState;
    switch (*state) {
        case State::kPrepared:
            response->set_state(task::v12::NOT_AUTHORIZED);
            break;
        case State::kQueued:
            response->set_state(task::v12::NOT_AUTHORIZED);
            break;
        case State::kOffered:
            response->set_state(task::v12::NOT_AUTHORIZED);
            break;
        case State::kReceiving:
            response->set_state(task::v12::NOT_AUTHORIZED);
            break;
        case State::kInputReady:
            response->set_state(task::v12::NOT_AUTHORIZED);
            break;
        case State::kAuthorized:
            response->set_state(task::v12::AUTHORIZED);
            break;
        case State::kReported:
            response->set_state(task::v12::RESULT_CONFIRMED);
            break;
        case State::kResultReceived:
            response->set_state(task::v12::RESULT_RECEIVED);
            break;
        case State::kCancelled:
            response->set_state(task::v12::DELIVERY_CANCELLED);
            break;
    }
}

void PluginInvocationRpc::ReportExecutionState(
    google::protobuf::RpcController*, const execution::v12::ExecutionStateReport* request,
    execution::v12::ExecutionControlResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);

    const auto state = request ? protocol::v12::ReadExecutionState(request->state()) : std::nullopt;
    if (!state || !IsValidUuid(request->reporter_instance_id()) ||
        request->expected_instance_id() != m_nodeInstanceId) {
        return;
    }
    response->set_accepted(m_tasks.ReportExecutionState(*state, request->reporter_instance_id()));
}

void PluginInvocationRpc::CancelChild(
    google::protobuf::RpcController*, const workflow::v12::CancelChildRequest* request,
    execution::v12::ExecutionControlResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);

    const auto taskId = request && IsValidUuid(request->caller_task_id())
                            ? std::optional<std::string>(request->caller_task_id())
                            : std::nullopt;
    if (!taskId || !IsValidRequestId(request->child_request_id()) || !IsValidUuid(request->requester_instance_id()) ||
        request->expected_instance_id() != m_nodeInstanceId ||
        std::holds_alternative<execution_contract::ExecutionOutcome>(
            m_tasks.ResolveCaller(*taskId, request->requester_instance_id())
        ) ||
        !m_cancelChild) {
        return;
    }
    response->set_accepted(m_cancelChild(*taskId, request->child_request_id()));
}

}  // namespace dcp
