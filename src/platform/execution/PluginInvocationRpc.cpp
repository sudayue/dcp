#include "PluginInvocationRpc.h"

#include <algorithm>
#include <exception>
#include <utility>

#include <brpc/closure_guard.h>
#include <brpc/controller.h>
#include <brpc/server.h>

#include "NodeExecutionService.h"
#include "transport/ExecutionCodec.h"

namespace dcp {
bool PluginInvocationRpc::RegisterServices(brpc::Server& server, bool registerSharedTaskServices)
{
    if (server.AddService(static_cast<task::v13::PluginTaskService*>(this), brpc::SERVER_DOESNT_OWN_SERVICE) != 0) {
        return false;
    }
    return !registerSharedTaskServices ||
           (server.AddService(static_cast<workflow::v13::WorkflowService*>(this), brpc::SERVER_DOESNT_OWN_SERVICE) ==
                0 &&
            server.AddService(
                static_cast<execution::v13::ExecutionReportService*>(this), brpc::SERVER_DOESNT_OWN_SERVICE
            ) == 0);
}

namespace {
using execution_contract::ExecutionCode;
}  // namespace

PluginInvocationRpc::PluginInvocationRpc(
    NodeExecutionService& tasks, std::string nodeInstanceId, std::size_t maxInputSize,
    std::function<bool(const std::string&, const std::string&)> cancelChild, PrepareChildStream prepareChildStream
)
    : m_tasks(tasks)
    , m_nodeInstanceId(std::move(nodeInstanceId))
    , m_cancelChild(std::move(cancelChild))
    , m_maxInputSize(maxInputSize)
    , m_prepareChildStream(std::move(prepareChildStream))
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
    google::protobuf::RpcController* controller, const workflow::v13::ChildTaskHeader* request,
    workflow::v13::ChildTaskResponse* response, google::protobuf::Closure* done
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
            if (auto classified = session->RejectHandshake(report)) {
                report = std::move(*classified);
            }
            // 取消已领取完成权时不再运行政策，但仍须提供合法的握手失败回复。
        } else if (auto* stream = dynamic_cast<brpc::Controller*>(controller); stream && stream->has_remote_stream()) {
            const auto budget = request ? request->remaining_timeout() : 1000;
            const auto remaining = std::max<std::uint64_t>(1, std::min<std::uint64_t>(budget, 120000));
            if (!m_relay.AcceptRejected(*stream, receivedAt + std::chrono::milliseconds(remaining))) {
                stream->SetFailed(brpc::EOVERCROWDED, "父节点子调用拒绝流容量已满");
                return;
            }
        }
        protocol::v13::WriteExecutionError(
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
        auto metadata = protocol::v13::ReadChildMetadata(*request, receivedAt, error);
        if (!metadata) {
            reject(failure(ExecutionCode::kInvalidArgument, std::move(error)));
            return;
        }
        const auto inputSize = TaskStream::ReadInputSize(*transport, m_maxInputSize, error);
        if (!inputSize) {
            reject(failure(execution_contract::ExecutionCode::kInvalidArgument, "输入流头非法：" + error));
            return;
        }
        metadata->request.inputSize = *inputSize;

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
        response->mutable_selected()->mutable_target()->set_operation(contract.selection.operation);
        response->mutable_selected()->set_input_encoding(protocol::v13::WritePayloadEncoding(contract.inputEncoding));
        response->mutable_selected()->set_output_encoding(protocol::v13::WritePayloadEncoding(contract.outputEncoding));
        response->mutable_selected()->set_plugin_instance_id(contract.pluginInstanceId);
        response->mutable_selected()->set_remaining_timeout(static_cast<std::uint64_t>(remaining));
        response->mutable_selected()->set_max_result_size(contract.request.maxResultSize);
    } catch (...) {
        reject(failure(ExecutionCode::kInternal, "父节点子调用流握手发生异常"));
    }
}

void PluginInvocationRpc::ClaimExecution(
    google::protobuf::RpcController*, const task::v13::TaskReference* request, task::v13::BoundTaskResponse* response,
    google::protobuf::Closure* done
)
{
    brpc::ClosureGuard completion(done);
    response->Clear();
    if (!request || request->task_id().empty() || request->plugin_instance_id().empty() ||
        request->expected_node_instance_id().empty()) {
        protocol::v13::WriteExecutionError(
            execution_contract::ExecutionFailure::Create(ExecutionCode::kInvalidArgument), "领取执行缺少任务或实例引用",
            response->mutable_error()
        );
        return;
    }
    if (request->expected_node_instance_id() != m_nodeInstanceId) {
        protocol::v13::WriteExecutionError(
            execution_contract::ExecutionFailure::Create(ExecutionCode::kInstanceMismatch), "领取执行的节点实例不匹配",
            response->mutable_error()
        );
        return;
    }
    auto deadline = std::chrono::steady_clock::time_point::max();
    const execution_contract::ExecutionReference reference{
        request->task_id(), request->plugin_instance_id(), request->expected_node_instance_id()
    };
    if (auto failure = m_tasks.ClaimExecution(reference, deadline)) {
        protocol::v13::WriteExecutionError(
            std::get<execution_contract::ExecutionFailure>(failure->value), failure->message, response->mutable_error()
        );
        return;
    }
    const auto remaining =
        std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count();
    if (remaining <= 0) {
        protocol::v13::WriteExecutionError(
            execution_contract::ExecutionFailure::Create(ExecutionCode::kTimeout), "执行授权返回前期限已到",
            response->mutable_error()
        );
        return;
    }
    response->set_remaining_timeout(static_cast<std::uint64_t>(remaining));
}

void PluginInvocationRpc::ReportTaskResult(
    google::protobuf::RpcController*, const task::v13::ReportTaskResultRequest* request,
    execution::v13::ExecutionControlResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard completion(done);

    if (!request || request->expected_node_instance_id() != m_nodeInstanceId) {
        return;
    }
    const auto metadata = m_tasks.QueryTask(request->task_id(), request->plugin_instance_id());
    if (!metadata) {
        return;
    }
    // 解码实际编码；权威账本在同一锁下与冻结编码、长度和回执校对，不从报文取预期值。
    // 该 RPC 只确认既有结果元数据，不再次发送正文。
    const auto& outcome = request->outcome();
    const auto result = protocol::v13::ReadTaskReport(outcome, metadata->requestId, metadata->selection, std::nullopt);
    const auto* report = std::get_if<TaskReport>(&result);
    if (!report) {
        return;
    }
    response->set_accepted(m_tasks.ReportTaskResult(request->task_id(), request->plugin_instance_id(), *report));
}

void PluginInvocationRpc::HandleActivity(
    const task::v13::ExecutionActivityRequest* request, task::v13::ExecutionActivityResponse* response,
    execution_contract::ExecutionActivityResult (NodeExecutionService::*
                                                     action)(const execution_contract::ExecutionActivityRequest&)
)
{
    response->Clear();
    try {
        if (!request) {
            protocol::v13::WriteExecutionError(
                execution_contract::ExecutionFailure::Create(ExecutionCode::kInvalidArgument), "活动许可请求缺失",
                response->mutable_error()
            );
            return;
        }
        const auto& reference = request->execution();
        execution_contract::ExecutionActivityRequest decoded{
            {reference.task_id(), reference.plugin_instance_id(), reference.expected_node_instance_id()},
            request->sequence()
        };
        auto result = (m_tasks.*action)(decoded);
        if (const auto* state = std::get_if<execution_contract::ExecutionActivityState>(&result)) {
            auto* encoded = response->mutable_state();
            encoded->set_sequence(state->sequence);
            switch (state->phase) {
                case execution_contract::ExecutionActivityPhase::kWaiting:
                    encoded->set_phase(task::v13::ExecutionActivityState::WAITING);
                    break;
                case execution_contract::ExecutionActivityPhase::kAcquired:
                    encoded->set_phase(task::v13::ExecutionActivityState::ACQUIRED);
                    break;
                case execution_contract::ExecutionActivityPhase::kReleased:
                    encoded->set_phase(task::v13::ExecutionActivityState::RELEASED);
                    break;
            }
            return;
        }
        auto& failure = std::get<execution_contract::ExecutionOutcome>(result);
        protocol::v13::WriteExecutionError(
            std::get<execution_contract::ExecutionFailure>(failure.value), failure.message, response->mutable_error()
        );
    } catch (const std::exception& error) {
        protocol::v13::WriteExecutionError(
            execution_contract::ExecutionFailure::Create(ExecutionCode::kInternal),
            std::string("活动许可边界异常：") + error.what(), response->mutable_error()
        );
    } catch (...) {
        protocol::v13::WriteExecutionError(
            execution_contract::ExecutionFailure::Create(ExecutionCode::kInternal), "活动许可边界发生未知异常",
            response->mutable_error()
        );
    }
}

void PluginInvocationRpc::AcquireExecutionActivity(
    google::protobuf::RpcController*, const task::v13::ExecutionActivityRequest* request,
    task::v13::ExecutionActivityResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard completion(done);
    HandleActivity(request, response, &NodeExecutionService::AcquireActivity);
}

void PluginInvocationRpc::QueryExecutionActivity(
    google::protobuf::RpcController*, const task::v13::ExecutionActivityRequest* request,
    task::v13::ExecutionActivityResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard completion(done);
    HandleActivity(request, response, &NodeExecutionService::QueryActivity);
}

void PluginInvocationRpc::ReleaseExecutionActivity(
    google::protobuf::RpcController*, const task::v13::ExecutionActivityRequest* request,
    task::v13::ExecutionActivityResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard completion(done);
    HandleActivity(request, response, &NodeExecutionService::ReleaseActivity);
}

void PluginInvocationRpc::QueryTaskDelivery(
    google::protobuf::RpcController*, const task::v13::QueryTaskDeliveryRequest* request,
    task::v13::QueryTaskDeliveryResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard completion(done);

    if (!request || request->task_id().empty() || request->plugin_instance_id().empty() ||
        request->expected_node_instance_id().empty()) {
        protocol::v13::WriteExecutionError(
            {ExecutionCode::kInvalidArgument, {}, {}, execution_contract::ExecutionFact::kMayContinue},
            "投递查询缺少任务或实例引用", response->mutable_error()
        );
        return;
    }
    if (request->expected_node_instance_id() != m_nodeInstanceId) {
        protocol::v13::WriteExecutionError(
            {ExecutionCode::kInstanceMismatch, {}, {}, execution_contract::ExecutionFact::kMayContinue},
            "投递查询的接收节点实例不匹配", response->mutable_error()
        );
        return;
    }

    const auto state = m_tasks.QueryDelivery(request->task_id(), request->plugin_instance_id());
    if (!state) {
        response->set_state(task::v13::UNKNOWN);
        return;
    }
    using State = NodeExecutionService::TaskDeliveryState;
    switch (*state) {
        case State::kPrepared:
            response->set_state(task::v13::NOT_AUTHORIZED);
            break;
        case State::kReceiving:
            response->set_state(task::v13::NOT_AUTHORIZED);
            break;
        case State::kAuthorized:
            response->set_state(task::v13::AUTHORIZED);
            break;
        case State::kReported:
            response->set_state(task::v13::RESULT_CONFIRMED);
            break;
        case State::kResultReceived:
            response->set_state(task::v13::RESULT_RECEIVED);
            break;
        case State::kCancelled:
            response->set_state(task::v13::DELIVERY_CANCELLED);
            break;
    }
}

void PluginInvocationRpc::ReportExecutionState(
    google::protobuf::RpcController*, const execution::v13::ExecutionStateReport* request,
    execution::v13::ExecutionControlResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);

    const auto state = request ? protocol::v13::ReadExecutionState(request->state()) : std::nullopt;
    if (!state || request->reporter_instance_id().empty() || request->expected_instance_id() != m_nodeInstanceId) {
        return;
    }
    response->set_accepted(m_tasks.ReportExecutionState(*state, request->reporter_instance_id()));
}

void PluginInvocationRpc::CancelChild(
    google::protobuf::RpcController*, const workflow::v13::CancelChildRequest* request,
    execution::v13::ExecutionControlResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);

    const auto taskId = request ? std::optional<std::string>(request->caller_task_id()) : std::nullopt;

    if (!taskId || request->child_request_id().empty() || request->child_request_id().size() > 128 ||
        request->requester_instance_id().empty() || request->expected_instance_id() != m_nodeInstanceId) {
        return;
    }
    const auto caller = m_tasks.ResolveCaller(*taskId, request->requester_instance_id());
    const bool callerRejected = std::holds_alternative<execution_contract::ExecutionOutcome>(caller);
    if (callerRejected || !m_cancelChild) {
        return;
    }
    response->set_accepted(m_cancelChild(*taskId, request->child_request_id()));
}

}  // namespace dcp
