#include "TaskInvocationRpcSupport.h"

#include <chrono>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <utility>

#include <brpc/closure_guard.h>

#include "infra/identity/Uuid.h"
#include "transport/ExecutionV5Codec.h"

namespace dcp::task_rpc {
using execution_contract::ExecutionCode;
using execution_contract::ExecutionOutcome;

namespace {
struct Reply
{
    google::protobuf::RpcController* controller;
    task::v5::InvokeChildResponse* response;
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
                    throw std::invalid_argument("子调用回复缺少固定的输出合同");
                }
                output = operation->output;
                protocol::v5::WriteDescriptor(result.descriptor, response->mutable_selected_plugin());
                response->set_selected_plugin_instance_id(result.pluginInstanceId);
            }
            protocol::v5::WriteOutcome(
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
}  // namespace

TaskInvocationRpcSupport::TaskInvocationRpcSupport(std::string instanceId, std::size_t maxInputBytes, Ports ports)
    : m_instanceId(std::move(instanceId))
    , m_maxInputBytes(maxInputBytes)
    , m_ports(std::move(ports))
{
    if (!m_ports.authorizeExecution || !m_ports.invokeChild) {
        throw std::invalid_argument("任务 RPC 必须提供执行授权和子调用端口");
    }
}

void TaskInvocationRpcSupport::InvokeChild(
    google::protobuf::RpcController* controller, const task::v5::InvokeChildRequest* request,
    task::v5::InvokeChildResponse* response, google::protobuf::Closure* done
) const
{
    brpc::ClosureGuard guard(done);
    const auto arrival = std::chrono::steady_clock::now();
    const auto reject = [&](ExecutionOutcome failure) {
        protocol::v5::WriteOutcome(
            request ? request->request_id() : "", {}, {}, {}, std::move(failure), response->mutable_execution()
        );
    };
    std::shared_ptr<Reply> reply;
    bool ownsCompletion = false;
    try {
        std::string error;
        auto invocation = request ? protocol::v5::ReadChildInvocation(*request, m_maxInputBytes, error) : std::nullopt;
        if (!invocation || !invocation->callerTaskId || invocation->request.taskId ||
            !invocation->expectedPluginInstanceId.empty()) {
            reject(ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "子调用封装或父作用域无效：" + error));
            return;
        }
        if (request->expected_instance_id() != m_instanceId) {
            reject(ExecutionOutcome::Failed(ExecutionCode::kInstanceMismatch, "子调用目的进程已更换"));
            return;
        }
        if (m_ports.validateCaller) {
            if (auto failure = m_ports.validateCaller(*invocation)) {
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
        m_ports.invokeChild(std::move(*invocation), deadline, [reply](execution_contract::ChildOutcome result) {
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

void TaskInvocationRpcSupport::AuthorizeExecution(
    google::protobuf::RpcController* controller, const task::v5::AuthorizeExecutionRequest* request,
    task::v5::AuthorizeExecutionResponse* response, google::protobuf::Closure* done
) const
{
    brpc::ClosureGuard guard(done);
    response->Clear();
    response->set_protocol_version(protocol::v5::kExecutionProtocolVersion);
    try {
        std::string error;
        auto metadata =
            request ? protocol::v5::ReadInvocation(request->metadata(), m_maxInputBytes, error) : std::nullopt;
        std::optional<ExecutionOutcome> failure;
        if (!metadata || !metadata->request.taskId || metadata->callerTaskId || !metadata->request.input.IsInline() ||
            metadata->request.input.ByteSize() != 0 || request->input_bytes() > m_maxInputBytes) {
            failure = ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "执行确认元数据非法：" + error);
        } else if (request->metadata().expected_instance_id() != m_instanceId) {
            failure = ExecutionOutcome::Failed(ExecutionCode::kInstanceMismatch, "执行确认目的进程已更换");
        } else {
            metadata->requesterInstanceId = request->requester_instance_id();
            if (!IsValidUuid(metadata->requesterInstanceId)) {
                throw std::invalid_argument("执行确认请求方 UUID 非法");
            }
            failure = m_ports.authorizeExecution(*metadata, static_cast<std::size_t>(request->input_bytes()));
        }
        response->set_authorized(!failure);
        if (!failure && metadata) {
            response->set_remaining_timeout_ms(metadata->remainingTimeoutMs);
        }
        if (failure) {
            execution::v5::ExecuteResponse failed;
            protocol::v5::WriteOutcome({}, {}, {}, {}, std::move(*failure), &failed);
            *response->mutable_error() = failed.error();
        }
    } catch (...) {
        if (controller) {
            controller->SetFailed("执行确认边界异常");
        }
    }
}
}  // namespace dcp::task_rpc
