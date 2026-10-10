
#include "NodeExecutionRpc.h"

#include <chrono>
#include <exception>
#include <limits>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <utility>

#include <brpc/closure_guard.h>

#include "NodeExecutionService.h"
#include "infra/identity/Uuid.h"
#include "transport/ExecutionV7Codec.h"

namespace dcp {
using dcp::execution_contract::ExecutionSuccess;
namespace {
using execution_contract::ExecutionCode;
using execution_contract::ExecutionOutcome;

struct Reply
{
    ~Reply() { brpc::ClosureGuard guard(done); }

    void Complete(ExecutionOutcome outcome)
    {
        google::protobuf::Closure* completion = nullptr;
        {
            std::lock_guard<std::mutex> lock(mutex);
            completion = std::exchange(done, nullptr);
        }
        if (!completion) {
            return;
        }
        brpc::ClosureGuard guard(completion);
        try {
            PayloadSchema schema;
            if (const auto* success = std::get_if<ExecutionSuccess>(&outcome.value)) {
                if (!IsValidUuid(success->receipt.pluginInstanceId)) {
                    outcome = ExecutionOutcome::Failed(
                        ExecutionCode::kInternal, "成功响应缺少实际插件回执", {}, std::nullopt, true
                    );
                } else {
                    schema = success->result.Schema();
                }
            }
            protocol::v7::WriteOutcome(requestId, selection, schema, {}, std::move(outcome), response);
        } catch (...) {
            controller->SetFailed("无法写入 Worker 执行响应");
        }
    }

    std::mutex mutex;
    google::protobuf::RpcController* controller = nullptr;
    execution::v7::ExecuteResponse* response = nullptr;
    google::protobuf::Closure* done = nullptr;
    std::string requestId;
    PluginSelection selection;
};

void Fail(
    std::string_view requestId, ExecutionCode code, const std::string& message, execution::v7::ExecuteResponse* response
)
{
    protocol::v7::WriteOutcome(requestId, {}, {}, {}, ExecutionOutcome::Rejected(code, message), response);
}
}  // namespace

NodeExecutionRpc::NodeExecutionRpc(
    dcp::NodeExecutionService& tasks, std::string nodeInstanceId, std::size_t maxInputBytes
)
    : m_tasks(tasks)
    , m_nodeInstanceId(std::move(nodeInstanceId))
    , m_capacity(static_cast<std::uint32_t>(tasks.MaxTaskCount()))
    , m_maxInputBytes(maxInputBytes)
{
    if (!IsValidUuid(m_nodeInstanceId) || tasks.MaxTaskCount() > std::numeric_limits<std::uint32_t>::max() ||
        maxInputBytes == 0 || maxInputBytes > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        throw std::invalid_argument("Worker 实例、计算容量或输入字节上限无效");
    }
}

void NodeExecutionRpc::SetReady(bool ready) noexcept
{
    m_ready.store(ready, std::memory_order_release);
}

void NodeExecutionRpc::WorkerProbe(
    google::protobuf::RpcController* controller, const node::v7::WorkerProbeRequest* request,
    node::v7::WorkerProbeResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);
    if (request->protocol_version() != protocol::v7::kExecutionProtocolVersion) {
        controller->SetFailed("Worker 探测协议版本不受支持");
        return;
    }
    response->set_instance_id(m_nodeInstanceId);
    response->set_capacity(m_capacity);
    response->set_protocol_version(protocol::v7::kExecutionProtocolVersion);
}

void NodeExecutionRpc::Execute(
    google::protobuf::RpcController* controller, const execution::v7::ExecuteRequest* request,
    execution::v7::ExecuteResponse* response, google::protobuf::Closure* done
)
{
    const auto arrival = node_execution::TimePoint::clock::now();
    brpc::ClosureGuard guard(done);
    std::string error;
    auto invocation = protocol::v7::ReadInvocation(*request, m_maxInputBytes, error);
    if (!invocation) {
        Fail(request->request_id(), ExecutionCode::kInvalidArgument, error, response);
        return;
    }
    if (request->expected_instance_id() != m_nodeInstanceId) {
        Fail(request->request_id(), ExecutionCode::kInstanceMismatch, "Worker 执行实例失配", response);
        return;
    }
    if (!IsValidUuid(invocation->binding.pluginInstanceId)) {
        Fail(request->request_id(), ExecutionCode::kInvalidArgument, "节点执行必须固定有效的插件实例 UUID", response);
        return;
    }
    if (!m_ready.load(std::memory_order_acquire)) {
        Fail(request->request_id(), ExecutionCode::kUnavailable, "Worker 尚未就绪", response);
        return;
    }
    std::shared_ptr<Reply> reply;
    bool ownsCompletion = false;
    try {
        reply = std::make_shared<Reply>();
        reply->requestId = invocation->request.requestId;
        reply->selection = execution_contract::MakePluginSelection(*invocation);
        reply->controller = controller;
        reply->response = response;
        reply->done = guard.release();
        ownsCompletion = true;
        const auto deadline = arrival + std::chrono::milliseconds(invocation->remainingTimeoutMs);
        m_tasks.ExecuteAsync(std::move(*invocation), deadline, [reply](ExecutionOutcome outcome) {
            reply->Complete(std::move(outcome));
        });
    } catch (const std::exception& error) {
        const auto message = "无法发起 Worker 执行：" + std::string(error.what());
        if (ownsCompletion) {
            reply->Complete(ExecutionOutcome::Failed(ExecutionCode::kInternal, message));
        } else {
            Fail(request->request_id(), ExecutionCode::kInternal, message, response);
        }
    }
}
void NodeExecutionRpc::CancelExecution(
    google::protobuf::RpcController*, const execution::v7::ExecutionControlRequest* request,
    execution::v7::ExecutionControlResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);
    response->set_protocol_version(7);
    const auto taskId =
        request && IsValidUuid(request->task_id()) ? std::optional<std::string>(request->task_id()) : std::nullopt;
    const auto reason = request ? protocol::v7::ReadExecutionCode(request->reason()) : std::nullopt;
    if (!taskId || !reason || request->protocol_version() != 7 || request->expected_instance_id() != m_nodeInstanceId) {
        return;
    }
    response->set_accepted(m_tasks.CancelExecution(*taskId, *reason));
}

void NodeExecutionRpc::QueryExecutionState(
    google::protobuf::RpcController*, const execution::v7::ExecutionControlRequest* request,
    execution::v7::ExecutionStateResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);
    response->set_protocol_version(7);
    const auto taskId =
        request && IsValidUuid(request->task_id()) ? std::optional<std::string>(request->task_id()) : std::nullopt;
    if (!taskId || request->protocol_version() != 7 || request->expected_instance_id() != m_nodeInstanceId) {
        return;
    }
    const auto state = m_tasks.QueryExecutionState(*taskId);
    response->set_known(state.has_value());
    if (state) {
        protocol::v7::WriteExecutionState(*state, response->mutable_state());
    }
}
}  // namespace dcp
