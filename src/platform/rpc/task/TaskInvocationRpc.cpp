#include "TaskInvocationRpc.h"

#include <chrono>
#include <memory>
#include <mutex>
#include <utility>

#include <brpc/closure_guard.h>

#include "common/Protocol/ExecutionV4Codec.h"
#include "runtime/task/TaskCoordinator.h"
#include "runtime/task/TaskService.h"

namespace dcp {
namespace {
using execution_contract::ExecutionCode;
using execution_contract::ExecutionOutcome;

struct Reply
{
    google::protobuf::RpcController* controller;
    task::v4::InvokeChildResponse* response;
    google::protobuf::Closure* done = nullptr;
    std::string requestId;
    PluginSelection selection;
    std::mutex mutex;
    bool completed = false;
    ~Reply() { brpc::ClosureGuard guard(done); }

    void Complete(execution_contract::ChildOutcome result)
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
            PayloadSchema output;
            if (result.outcome.IsSucceeded()) {
                const auto* operation = FindPluginOperation(result.descriptor, selection.operation);
                if (!operation || !MatchesPlugin(result.descriptor, selection)) {
                    result.outcome = ExecutionOutcome::Failed(ExecutionCode::kInternal, "子调用输出合同缺失");
                } else {
                    output = operation->output;
                    protocol::v4::WriteDescriptor(result.descriptor, response->mutable_selected_plugin());
                    response->set_selected_plugin_instance_id(result.pluginInstanceId);
                }
            }
            protocol::v4::WriteOutcome(
                requestId, selection, output, result.pluginInstanceId, std::move(result.outcome),
                response->mutable_execution()
            );
        } catch (...) {
            if (controller) {
                controller->SetFailed("无法写入子调用响应");
            }
        }
    }
};

void Handle(
    google::protobuf::RpcController* controller, const execution::v4::ExecuteRequest* request,
    task::v4::InvokeChildResponse* response, google::protobuf::Closure* done, const std::string& instanceId,
    std::size_t maxInputBytes,
    const std::function<std::optional<ExecutionOutcome>(const execution_contract::TaskScope&)>& validate,
    const execution_contract::ChildInvokePort& invoke
)
{
    brpc::ClosureGuard guard(done);
    const auto arrival = std::chrono::steady_clock::now();
    const auto reject = [&](ExecutionOutcome failure) {
        protocol::v4::WriteOutcome(
            request ? request->request_id() : "", {}, {}, {}, std::move(failure), response->mutable_execution()
        );
    };
    std::shared_ptr<Reply> reply;
    bool ownsCompletion = false;
    try {
        std::string error;
        auto invocation = request ? protocol::v4::ReadInvocation(*request, maxInputBytes, error) : std::nullopt;
        if (!invocation || !invocation->callerScope || invocation->request.scope ||
            !invocation->expectedPluginInstanceId.empty()) {
            reject(ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "子调用封装或父作用域无效：" + error));
            return;
        }
        if (request->expected_instance_id() != instanceId) {
            reject(ExecutionOutcome::Failed(ExecutionCode::kInstanceMismatch, "子调用目的进程已更换"));
            return;
        }
        if (validate) {
            if (auto failure = validate(*invocation->callerScope)) {
                reject(std::move(*failure));
                return;
            }
        }
        const auto deadline = arrival + std::chrono::milliseconds(invocation->remainingTimeoutMs);
        reply = std::make_shared<Reply>();
        reply->controller = controller;
        reply->response = response;
        reply->requestId = invocation->request.requestId;
        reply->selection = execution_contract::MakePluginSelection(*invocation);
        reply->done = guard.release();
        ownsCompletion = true;
        invoke(std::move(*invocation), deadline, [reply](execution_contract::ChildOutcome result) {
            reply->Complete(std::move(result));
        });
    } catch (...) {
        auto failure = ExecutionOutcome::Failed(ExecutionCode::kInternal, "子调用协议边界异常");
        if (ownsCompletion) {
            reply->Complete({std::move(failure)});
        } else {
            reject(std::move(failure));
        }
    }
}
}  // namespace

namespace {
void Authorize(
    google::protobuf::RpcController* controller, const task::v4::AuthorizeExecutionRequest* request,
    task::v4::AuthorizeExecutionResponse* response, google::protobuf::Closure* done, const std::string& instanceId,
    std::size_t maxInputBytes,
    const std::function<std::optional<ExecutionOutcome>(execution_contract::ExecutionInvocation&, std::size_t)>&
        validate
)
{
    brpc::ClosureGuard guard(done);
    response->Clear();
    response->set_protocol_version(protocol::v4::kExecutionProtocolVersion);
    try {
        std::string error;
        auto metadata =
            request ? protocol::v4::ReadInvocation(request->metadata(), maxInputBytes, error) : std::nullopt;
        std::optional<ExecutionOutcome> failure;
        if (!metadata || !metadata->request.scope || metadata->callerScope || !metadata->request.input.IsInline() ||
            metadata->request.input.ByteSize() != 0 || request->input_bytes() > maxInputBytes) {
            failure = ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "执行确认元数据非法：" + error);
        } else if (request->metadata().expected_instance_id() != instanceId) {
            failure = ExecutionOutcome::Failed(ExecutionCode::kInstanceMismatch, "执行确认目的进程已更换");
        } else {
            failure = validate(*metadata, static_cast<std::size_t>(request->input_bytes()));
        }
        response->set_authorized(!failure);
        if (!failure && metadata) {
            response->set_remaining_timeout_ms(metadata->remainingTimeoutMs);
        }
        if (failure) {
            execution::v4::ExecuteResponse failed;
            protocol::v4::WriteOutcome({}, {}, {}, {}, std::move(*failure), &failed);
            *response->mutable_error() = failed.error();
        }
    } catch (...) {
        if (controller) {
            controller->SetFailed("执行确认边界异常");
        }
    }
}
}  // namespace

TaskInvocationRpc::TaskInvocationRpc(
    TaskService& tasks, std::string nodeInstanceId, execution_contract::ChildInvokePort invoke,
    std::size_t maxInputBytes, std::function<bool(const execution_contract::TaskScope&, const std::string&)> cancelChild
)
    : m_tasks(tasks)
    , m_nodeInstanceId(std::move(nodeInstanceId))
    , m_invoke(std::move(invoke))
    , m_cancelChild(std::move(cancelChild))
    , m_maxInputBytes(maxInputBytes)
{
}

void TaskInvocationRpc::InvokeChild(
    google::protobuf::RpcController* controller, const execution::v4::ExecuteRequest* request,
    task::v4::InvokeChildResponse* response, google::protobuf::Closure* done
)
{
    Handle(
        controller, request, response, done, m_nodeInstanceId, m_maxInputBytes,
        [this](const execution_contract::TaskScope& scope) { return m_tasks.ValidateCaller(scope); }, m_invoke
    );
}

void TaskInvocationRpc::AuthorizeExecution(
    google::protobuf::RpcController* controller, const task::v4::AuthorizeExecutionRequest* request,
    task::v4::AuthorizeExecutionResponse* response, google::protobuf::Closure* done
)
{
    Authorize(
        controller, request, response, done, m_nodeInstanceId, m_maxInputBytes,
        [this](execution_contract::ExecutionInvocation& metadata, std::size_t inputBytes) {
            return m_tasks.AuthorizeExecution(metadata, inputBytes);
        }
    );
}

TaskControlRpc::TaskControlRpc(TaskCoordinator& tasks, std::string controlInstanceId, std::size_t maxInputBytes)
    : m_tasks(tasks)
    , m_controlInstanceId(std::move(controlInstanceId))
    , m_maxInputBytes(maxInputBytes)
{
}

void TaskControlRpc::InvokeChild(
    google::protobuf::RpcController* controller, const execution::v4::ExecuteRequest* request,
    task::v4::InvokeChildResponse* response, google::protobuf::Closure* done
)
{
    Handle(
        controller, request, response, done, m_controlInstanceId, m_maxInputBytes, {},
        [this](
            execution_contract::ExecutionInvocation invocation, TaskTimePoint deadline,
            execution_contract::ChildDone completion
        ) { m_tasks.InvokeChild(std::move(invocation), deadline, std::move(completion)); }
    );
}

void TaskControlRpc::AuthorizeExecution(
    google::protobuf::RpcController* controller, const task::v4::AuthorizeExecutionRequest* request,
    task::v4::AuthorizeExecutionResponse* response, google::protobuf::Closure* done
)
{
    Authorize(
        controller, request, response, done, m_controlInstanceId, m_maxInputBytes,
        [this](execution_contract::ExecutionInvocation& metadata, std::size_t inputBytes) {
            return m_tasks.AuthorizeExecution(metadata, inputBytes);
        }
    );
}
void TaskInvocationRpc::ReportExecutionState(
    google::protobuf::RpcController*, const execution::v4::ExecutionStateReport* request,
    execution::v4::ExecutionControlResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);
    response->set_protocol_version(4);
    const auto state = request ? protocol::v4::ReadExecutionState(request->state()) : std::nullopt;
    if (!state || request->protocol_version() != 4 || request->expected_instance_id() != m_nodeInstanceId) {
        return;
    }
    response->set_accepted(m_tasks.ReportExecutionState(*state));
}

void TaskControlRpc::ReportExecutionState(
    google::protobuf::RpcController*, const execution::v4::ExecutionStateReport* request,
    execution::v4::ExecutionControlResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);
    response->set_protocol_version(4);
    const auto state = request ? protocol::v4::ReadExecutionState(request->state()) : std::nullopt;
    if (!state || request->protocol_version() != 4 || request->expected_instance_id() != m_controlInstanceId) {
        return;
    }
    response->set_accepted(m_tasks.ReportExecutionState(*state));
}

void TaskInvocationRpc::CancelChild(
    google::protobuf::RpcController*, const task::v4::CancelChildRequest* request,
    execution::v4::ExecutionControlResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);
    response->set_protocol_version(4);
    const auto scope = request ? protocol::v4::ReadScope(request->caller_scope()) : std::nullopt;
    if (!scope || request->protocol_version() != 4 || request->expected_instance_id() != m_nodeInstanceId ||
        m_tasks.ValidateCaller(*scope) || !m_cancelChild) {
        return;
    }
    response->set_accepted(m_cancelChild(*scope, request->child_request_id()));
}

void TaskControlRpc::CancelChild(
    google::protobuf::RpcController*, const task::v4::CancelChildRequest* request,
    execution::v4::ExecutionControlResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);
    response->set_protocol_version(4);
    const auto scope = request ? protocol::v4::ReadScope(request->caller_scope()) : std::nullopt;
    if (!scope || request->protocol_version() != 4 || request->expected_instance_id() != m_controlInstanceId) {
        return;
    }
    response->set_accepted(m_tasks.CancelChild(*scope, request->child_request_id()));
}
}  // namespace dcp
