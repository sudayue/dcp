#include "TaskControlRpc.h"

#include <algorithm>
#include <limits>
#include <utility>

#include <brpc/closure_guard.h>
#include <brpc/controller.h>

#include "TaskCoordinator.h"
#include "infra/identity/Uuid.h"
#include "transport/ExecutionCodec.h"

namespace dcp {
namespace {
using execution_contract::BoundExecution;
using execution_contract::ExecutionDone;

task_rpc::TaskInvocationRpcSupport::Ports BindTaskInvocation(TaskCoordinator& tasks)
{
    task_rpc::TaskInvocationRpcSupport::Ports ports;
    ports.authorizeExecution = [&tasks](execution_contract::ExecutionAuthorization& metadata) {
        return tasks.AuthorizeExecution(metadata);
    };
    ports.invokeChild = [&tasks](
                            execution_contract::ChildInvocation invocation, TaskTimePoint deadline, ExecutionDone done
                        ) { tasks.InvokeChild(std::move(invocation), deadline, std::move(done)); };
    return ports;
}
}  // namespace

TaskControlRpc::TaskControlRpc(
    TaskCoordinator& tasks, std::string controlInstanceId, std::size_t maxInputBytes, PrepareDispatch prepareDispatch
)
    : m_tasks(tasks)
    , m_controlInstanceId(std::move(controlInstanceId))
    , m_invocationRpc(m_controlInstanceId, maxInputBytes, BindTaskInvocation(tasks))
    , m_maxInputBytes(maxInputBytes)
    , m_prepareDispatch(std::move(prepareDispatch))
{
}

void TaskControlRpc::CloseStreams()
{
    m_relay.Close();
}
bool TaskControlRpc::WaitStreamsDrained(std::chrono::milliseconds timeout)
{
    return m_relay.WaitDrained(timeout);
}
void TaskControlRpc::InvokeChildStream(
    google::protobuf::RpcController* controller, const task_stream::v8::TaskStreamOpenRequest* request,
    task_stream::v8::TaskStreamOpenResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard completion(done);
    const auto receivedAt = TaskTimePoint::clock::now();
    response->Clear();
    response->set_protocol_version(8);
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
                stream->SetFailed(brpc::EOVERCROWDED, "子任务拒绝握手的流容量已满");
                return;
            }
        }
        task_stream::v8::DeliveryOutcome encoded;
        protocol::v8::WriteTaskReport(
            "", {}, {}, {},
            {std::get<execution_contract::ExecutionFailure>(std::move(report.value)), std::move(report.message)},
            &encoded
        );
        *response->mutable_error() = std::move(*encoded.mutable_error());
    };
    try {
        auto* transport = dynamic_cast<brpc::Controller*>(controller);
        if (!transport || !request || request->protocol_version() != 8 || !m_prepareDispatch) {
            reject(failure(execution_contract::ExecutionCode::kUnavailable, "控制端子任务流端口未就绪"));
            return;
        }
        std::string error;
        auto metadata = protocol::v8::ReadChildMetadata(request->child(), m_maxInputBytes, error);
        if (!metadata) {
            reject(failure(execution_contract::ExecutionCode::kInvalidArgument, std::move(error)));
            return;
        }
        if (request->child().expected_instance_id() != m_controlInstanceId ||
            metadata->expectedControlInstanceId != m_controlInstanceId ||
            metadata->requesterInstanceId != metadata->expectedNodeInstanceId) {
            reject(failure(execution_contract::ExecutionCode::kInstanceMismatch, "子任务流的控制代次或父节点来源不符"));
            return;
        }
        TaskStreamContext context;
        context.requestId = metadata->call.requestId;
        context.selection = metadata->call.selection;
        context.inputBytes = metadata->call.inputBytes;
        context.maxInputBytes = m_maxInputBytes;
        context.maxResultBytes = metadata->call.maxResultBytes;
        context.deadline = receivedAt + std::chrono::milliseconds(metadata->call.remainingTimeoutMs);
        auto prepared = PrepareChildStream(*metadata, context);
        if (auto* rejected = std::get_if<TaskReport>(&prepared)) {
            reject(std::move(*rejected));
            return;
        }
        auto dispatch = std::get<Dispatch>(std::move(prepared));
        context.classifyFailure = dispatch.classifyFailure;
        context.returned = dispatch.returned;
        session = m_relay.Accept(*transport, context, dispatch.complete);
        if (!session) {
            reject(failure(execution_contract::ExecutionCode::kUnavailable, "子任务中转容量不足"));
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
            reject(failure(execution_contract::ExecutionCode::kUnavailable, "子任务两端握手确认前已关闭"));
            return;
        }
        protocol::v8::WritePayloadSchema(context.outputSchema, response->mutable_output_schema());
        response->set_plugin_instance_id(context.pluginInstanceId);
        const auto remaining =
            std::chrono::duration_cast<std::chrono::milliseconds>(context.deadline - TaskTimePoint::clock::now())
                .count();
        if (remaining <= 0) {
            reject(failure(execution_contract::ExecutionCode::kTimeout, "子任务流握手结束时已超期"));
            return;
        }
        response->set_remaining_timeout_ms(static_cast<std::uint64_t>(remaining));
        response->set_accepted(true);
    } catch (...) {
        reject(failure(execution_contract::ExecutionCode::kInternal, "控制端子任务流握手发生异常"));
    }
}

std::variant<TaskControlRpc::Dispatch, TaskReport> TaskControlRpc::PrepareChildStream(
    execution_contract::ChildCallMetadata metadata, TaskStreamContext& context
)
{
    if (!m_prepareDispatch) {
        return TaskReport{
            execution_contract::ExecutionFailure{
                execution_contract::ExecutionCode::kUnavailable,
                {},
                std::nullopt,
                execution_contract::ExecutionFact::kNotStarted
            },
            "子任务流派发端口未装配"
        };
    }
    auto prepared = m_tasks.PrepareChildTask(std::move(metadata), context.deadline);
    if (auto* failure = std::get_if<TaskReport>(&prepared)) {
        return std::move(*failure);
    }
    auto task = std::get<std::shared_ptr<TaskCoordinator::Task>>(std::move(prepared));
    const auto* operation =
        FindPluginOperation(task->Target().descriptor.operations, task->Metadata().selection.operation);
    context.requestId = task->Metadata().requestId;
    context.selection = task->Metadata().selection;
    context.inputBytes = task->Metadata().inputBytes;
    context.maxInputBytes = m_maxInputBytes;
    context.maxResultBytes = task->Metadata().maxResultBytes;
    context.outputSchema = operation->output;
    context.pluginInstanceId = task->Metadata().binding.pluginInstanceId;
    context.deadline = task->Deadline();
    auto dispatching = m_prepareDispatch(task->Target(), task->Metadata(), task->Deadline());
    if (auto* failure = std::get_if<TaskReport>(&dispatching)) {
        task->Complete(*failure);
        return std::move(*failure);
    }
    auto dispatch = std::get<Dispatch>(std::move(dispatching));
    if (!dispatch.open) {
        return TaskReport{
            execution_contract::ExecutionFailure{
                execution_contract::ExecutionCode::kUnavailable,
                {},
                std::nullopt,
                execution_contract::ExecutionFact::kNotStarted
            },
            "子任务流派发缺少握手端口"
        };
    }
    dispatch.open = [task, open = std::move(dispatch.open
                           )](TaskRelay::Session& relay, TaskStreamContext& selected) -> std::optional<TaskReport> {
        if (!task->Begin()) {
            return TaskReport{
                execution_contract::ExecutionFailure{
                    execution_contract::ExecutionCode::kUnavailable,
                    {},
                    std::nullopt,
                    execution_contract::ExecutionFact::kNotStarted
                },
                "子任务转发权已领取或任务已完成"
            };
        }
        return open(relay, selected);
    };
    dispatch.complete = [task, complete = std::move(dispatch.complete)](TaskReport report) {
        if (complete) {
            complete(report);
        }
        task->Complete(std::move(report));
    };
    dispatch.returned = [task, returned = std::move(dispatch.returned)] {
        if (returned) {
            returned();
        }
        task->ObserveReturned();
    };
    return dispatch;
}

void TaskControlRpc::InvokeChild(
    google::protobuf::RpcController* controller, const task::v8::InvokeChildRequest* request,
    task::v8::InvokeChildResponse* response, google::protobuf::Closure* done
)
{
    m_invocationRpc.InvokeChild(controller, request, response, done);
}

void TaskControlRpc::AuthorizeExecution(
    google::protobuf::RpcController* controller, const task::v8::AuthorizeExecutionRequest* request,
    task::v8::AuthorizeExecutionResponse* response, google::protobuf::Closure* done
)
{
    m_invocationRpc.AuthorizeExecution(controller, request, response, done);
}

void TaskControlRpc::ReportExecutionState(
    google::protobuf::RpcController*, const execution::v8::ExecutionStateReport* request,
    execution::v8::ExecutionControlResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);
    response->set_protocol_version(8);
    const auto state = request ? protocol::v8::ReadExecutionState(request->state()) : std::nullopt;
    if (!state || !IsValidUuid(request->reporter_instance_id()) || request->protocol_version() != 8 ||
        request->expected_instance_id() != m_controlInstanceId) {
        return;
    }
    response->set_accepted(m_tasks.ReportExecutionState(*state, request->reporter_instance_id()));
}

void TaskControlRpc::CancelChild(
    google::protobuf::RpcController*, const task::v8::CancelChildRequest* request,
    execution::v8::ExecutionControlResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);
    response->set_protocol_version(8);
    const auto taskId = request && IsValidUuid(request->caller_task_id())
                            ? std::optional<std::string>(request->caller_task_id())
                            : std::nullopt;
    if (!taskId || !IsValidUuid(request->requester_instance_id()) || request->protocol_version() != 8 ||
        request->expected_instance_id() != m_controlInstanceId) {
        return;
    }
    response->set_accepted(m_tasks.CancelChild(
        *taskId, request->child_request_id(), request->requester_instance_id(), request->caller_plugin_instance_id()
    ));
}
}  // namespace dcp
