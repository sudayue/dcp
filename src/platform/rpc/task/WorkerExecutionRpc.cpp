#include "WorkerExecutionRpc.h"

#include <chrono>
#include <exception>
#include <limits>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <utility>

#include <brpc/closure_guard.h>

#include "Identity/Uuid.h"
#include "common/Protocol/ExecutionV4Codec.h"
#include "runtime/task/TaskService.h"

namespace dcp {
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
            if (outcome.IsSucceeded() && !outcome.Receipt()) {
                outcome = ExecutionOutcome::Failed(
                    ExecutionCode::kInternal, "成功响应缺少实际插件回执", {}, std::nullopt, true
                );
            }
            const auto& result = outcome.Result();
            const PayloadSchema schema{result.schemaId, result.schemaVersion, result.encoding};
            protocol::v4::WriteOutcome(requestId, selection, schema, {}, std::move(outcome), response);
        } catch (...) {
            controller->SetFailed("无法写入 Worker 执行响应");
        }
    }

    std::mutex mutex;
    google::protobuf::RpcController* controller = nullptr;
    execution::v4::ExecuteResponse* response = nullptr;
    google::protobuf::Closure* done = nullptr;
    std::string requestId;
    PluginSelection selection;
};

void Fail(
    std::string_view requestId, ExecutionCode code, const std::string& message, execution::v4::ExecuteResponse* response
)
{
    protocol::v4::WriteOutcome(requestId, {}, {}, {}, ExecutionOutcome::Rejected(code, message), response);
}
}  // namespace

WorkerExecutionRpc::WorkerExecutionRpc(TaskService& tasks, std::string workerInstanceId, std::size_t maxInputBytes)
    : m_tasks(tasks)
    , m_workerInstanceId(std::move(workerInstanceId))
    , m_capacity(static_cast<std::uint32_t>(tasks.MaxTaskCount()))
    , m_maxInputBytes(maxInputBytes)
{
    if (!IsValidUuid(m_workerInstanceId) || tasks.MaxTaskCount() > std::numeric_limits<std::uint32_t>::max() ||
        maxInputBytes == 0 || maxInputBytes > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        throw std::invalid_argument("Worker 实例、计算容量或输入字节上限无效");
    }
}

void WorkerExecutionRpc::SetReady(bool ready) noexcept
{
    m_ready.store(ready, std::memory_order_release);
}

void WorkerExecutionRpc::WorkerProbe(
    google::protobuf::RpcController* controller, const node::v4::WorkerProbeRequest* request,
    node::v4::WorkerProbeResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);
    if (request->protocol_version() != protocol::v4::kExecutionProtocolVersion) {
        controller->SetFailed("Worker 探测协议版本不受支持");
        return;
    }
    response->set_instance_id(m_workerInstanceId);
    response->set_capacity(m_capacity);
    response->set_protocol_version(protocol::v4::kExecutionProtocolVersion);
}

void WorkerExecutionRpc::Execute(
    google::protobuf::RpcController* controller, const execution::v4::ExecuteRequest* request,
    execution::v4::ExecuteResponse* response, google::protobuf::Closure* done
)
{
    const auto arrival = worker::TimePoint::clock::now();
    brpc::ClosureGuard guard(done);
    std::string error;
    auto invocation = protocol::v4::ReadInvocation(*request, m_maxInputBytes, error);
    if (!invocation) {
        Fail(request->request_id(), ExecutionCode::kInvalidArgument, error, response);
        return;
    }
    if (request->expected_instance_id() != m_workerInstanceId) {
        Fail(request->request_id(), ExecutionCode::kInstanceMismatch, "Worker 执行实例失配", response);
        return;
    }
    if (!IsValidUuid(invocation->expectedPluginInstanceId)) {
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
void WorkerExecutionRpc::CancelExecution(
    google::protobuf::RpcController*, const execution::v4::ExecutionControlRequest* request,
    execution::v4::ExecutionControlResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);
    response->set_protocol_version(4);
    const auto scope = request ? protocol::v4::ReadScope(request->scope()) : std::nullopt;
    const auto reason = request ? protocol::v4::ReadExecutionCode(request->reason()) : std::nullopt;
    if (!scope || !reason || request->protocol_version() != 4 ||
        request->expected_instance_id() != m_workerInstanceId) {
        return;
    }
    response->set_accepted(m_tasks.CancelExecution(*scope, *reason));
}

void WorkerExecutionRpc::QueryExecutionState(
    google::protobuf::RpcController*, const execution::v4::ExecutionControlRequest* request,
    execution::v4::ExecutionStateResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);
    response->set_protocol_version(4);
    const auto scope = request ? protocol::v4::ReadScope(request->scope()) : std::nullopt;
    if (!scope || request->protocol_version() != 4 || request->expected_instance_id() != m_workerInstanceId) {
        return;
    }
    const auto state = m_tasks.QueryExecutionState(*scope);
    response->set_known(state.has_value());
    if (state) {
        protocol::v4::WriteExecutionState(*state, response->mutable_state());
    }
}
}  // namespace dcp
