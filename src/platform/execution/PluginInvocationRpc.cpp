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

task_rpc::TaskInvocationRpcSupport::Ports BindTaskInvocation(
    NodeExecutionService& tasks, execution_contract::ChildInvokePort invoke
)
{
    task_rpc::TaskInvocationRpcSupport::Ports ports;
    ports.validateCaller = [&tasks](execution_contract::ChildInvocation& invocation) {
        return tasks.PrepareChild(invocation);
    };
    ports.authorizeExecution = [&tasks](execution_contract::ExecutionAuthorization& metadata) {
        return tasks.AuthorizeExecution(metadata);
    };
    ports.invokeChild = std::move(invoke);
    return ports;
}
}  // namespace

PluginInvocationRpc::PluginInvocationRpc(
    NodeExecutionService& tasks, std::string nodeInstanceId, execution_contract::ChildInvokePort invoke,
    std::size_t maxInputBytes, std::function<bool(const std::string&, const std::string&)> cancelChild,
    PrepareChildStream prepareChildStream
)
    : m_tasks(tasks)
    , m_nodeInstanceId(std::move(nodeInstanceId))
    , m_invocationRpc(m_nodeInstanceId, maxInputBytes, BindTaskInvocation(tasks, std::move(invoke)))
    , m_cancelChild(std::move(cancelChild))
    , m_maxInputBytes(maxInputBytes)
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
    google::protobuf::RpcController* controller, const task_stream::v8::TaskStreamOpenRequest* request,
    task_stream::v8::TaskStreamOpenResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard completion(done);
    const auto receivedAt = std::chrono::steady_clock::now();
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
                stream->SetFailed(brpc::EOVERCROWDED, "父节点子调用拒绝流容量已满");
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
        if (!transport || !request || request->protocol_version() != 8 || !m_prepareChildStream) {
            reject(failure(ExecutionCode::kUnavailable, "父节点子调用流能力未就绪"));
            return;
        }
        std::string error;
        auto metadata = protocol::v8::ReadChildMetadata(request->child(), m_maxInputBytes, error);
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
        protocol::v8::WritePayloadSchema(context.outputSchema, response->mutable_output_schema());
        response->set_plugin_instance_id(context.pluginInstanceId);
        response->set_remaining_timeout_ms(static_cast<std::uint64_t>(remaining));
        response->set_accepted(true);
    } catch (...) {
        reject(failure(ExecutionCode::kInternal, "父节点子调用流握手发生异常"));
    }
}

void PluginInvocationRpc::InvokeChild(
    google::protobuf::RpcController* controller, const task::v8::InvokeChildRequest* request,
    task::v8::InvokeChildResponse* response, google::protobuf::Closure* done
)
{
    m_invocationRpc.InvokeChild(controller, request, response, done);
}

void PluginInvocationRpc::AuthorizeExecution(
    google::protobuf::RpcController* controller, const task::v8::AuthorizeExecutionRequest* request,
    task::v8::AuthorizeExecutionResponse* response, google::protobuf::Closure* done
)
{
    m_invocationRpc.AuthorizeExecution(controller, request, response, done);
}

void PluginInvocationRpc::ReportExecutionState(
    google::protobuf::RpcController*, const execution::v8::ExecutionStateReport* request,
    execution::v8::ExecutionControlResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);
    response->set_protocol_version(8);
    const auto state = request ? protocol::v8::ReadExecutionState(request->state()) : std::nullopt;
    if (!state || !IsValidUuid(request->reporter_instance_id()) || request->protocol_version() != 8 ||
        request->expected_instance_id() != m_nodeInstanceId) {
        return;
    }
    response->set_accepted(m_tasks.ReportExecutionState(*state, request->reporter_instance_id()));
}

void PluginInvocationRpc::CancelChild(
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
        request->expected_instance_id() != m_nodeInstanceId ||
        m_tasks.ValidateCaller(*taskId, request->requester_instance_id()) || !m_cancelChild) {
        return;
    }
    response->set_accepted(m_cancelChild(*taskId, request->child_request_id()));
}

}  // namespace dcp
