
#include "NodeExecutionRpc.h"

#include <chrono>
#include <exception>
#include <limits>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <utility>

#include <brpc/closure_guard.h>
#include <brpc/controller.h>

#include "NodeExecutionService.h"
#include "PluginClient.h"
#include "infra/identity/Uuid.h"
#include "infra/log/Log.h"
#include "transport/ExecutionCodec.h"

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
            protocol::v8::WriteOutcome(requestId, selection, schema, {}, std::move(outcome), response);
        } catch (...) {
            controller->SetFailed("无法写入 Worker 执行响应");
        }
    }

    std::mutex mutex;
    google::protobuf::RpcController* controller = nullptr;
    execution::v8::ExecuteResponse* response = nullptr;
    google::protobuf::Closure* done = nullptr;
    std::string requestId;
    PluginSelection selection;
};

void Fail(
    std::string_view requestId, ExecutionCode code, const std::string& message, execution::v8::ExecuteResponse* response
)
{
    protocol::v8::WriteOutcome(requestId, {}, {}, {}, ExecutionOutcome::Rejected(code, message), response);
}
}  // namespace

NodeExecutionRpc::NodeExecutionRpc(
    dcp::NodeExecutionService& tasks, std::string nodeInstanceId, std::size_t maxInputBytes
)
    : m_tasks(tasks)
    , m_relay(TaskRelayOptions{tasks.MaxTaskCount()})
    , m_nodeInstanceId(std::move(nodeInstanceId))
    , m_capacity(static_cast<std::uint32_t>(tasks.MaxTaskCount()))
    , m_maxInputBytes(maxInputBytes)
{
    if (!IsValidUuid(m_nodeInstanceId) || tasks.MaxTaskCount() > std::numeric_limits<std::uint32_t>::max() ||
        maxInputBytes == 0 || maxInputBytes > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        throw std::invalid_argument("Worker 实例、计算容量或输入字节上限无效");
    }
}

NodeExecutionRpc::NodeExecutionRpc(
    dcp::NodeExecutionService& tasks, PluginClient& client, std::string nodeInstanceId, std::size_t maxInputBytes
)
    : NodeExecutionRpc(tasks, std::move(nodeInstanceId), maxInputBytes)
{
    m_pluginClient = &client;
}
void NodeExecutionRpc::CloseStreams()
{
    m_relay.Close();
}
bool NodeExecutionRpc::WaitStreamsDrained(std::chrono::milliseconds timeout)
{
    return m_relay.WaitDrained(timeout);
}
void NodeExecutionRpc::ExecuteStream(
    google::protobuf::RpcController* controller, const task_stream::v8::TaskStreamOpenRequest* request,
    task_stream::v8::TaskStreamOpenResponse* response, google::protobuf::Closure* done
)
{
    std::shared_ptr<TaskRelay::Session> session;
    brpc::ClosureGuard completion(done);
    const auto receivedAt = node_execution::TimePoint::clock::now();
    response->Clear();
    response->set_protocol_version(8);
    const auto reject = [&](TaskReport failure) {
        if (session) {
            session->RejectHandshake(failure);
        } else if (auto* stream = dynamic_cast<brpc::Controller*>(controller); stream && stream->has_remote_stream()) {
            const auto remaining =
                request ? std::min<std::uint64_t>(request->invocation().call().remaining_timeout_ms(), 120000) : 1000;
            if (!m_relay.AcceptRejected(
                    *stream, receivedAt + std::chrono::milliseconds(std::max<std::uint64_t>(1, remaining))
                )) {
                stream->SetFailed(brpc::EOVERCROWDED, "拒绝握手的流容量已满");
                return;
            }
        }
        task_stream::v8::DeliveryOutcome encoded;
        protocol::v8::WriteTaskReport(
            "", {}, {}, {},
            {std::get<execution_contract::ExecutionFailure>(std::move(failure.value)), std::move(failure.message)},
            &encoded
        );
        *response->mutable_error() = std::move(*encoded.mutable_error());
    };
    const auto localFailure = [](ExecutionCode code, std::string message) {
        return TaskReport{
            execution_contract::ExecutionFailure{
                code, {}, std::nullopt, execution_contract::ExecutionFact::kNotStarted
            },
            std::move(message)
        };
    };
    try {
        auto* transport = dynamic_cast<brpc::Controller*>(controller);
        if (!transport || !request || request->protocol_version() != 8 || !m_pluginClient ||
            !m_ready.load(std::memory_order_acquire)) {
            reject(localFailure(ExecutionCode::kUnavailable, "节点流能力未就绪或握手协议无效"));
            return;
        }
        std::string error;
        auto metadata = protocol::v8::ReadStreamAuthorization(request->invocation(), m_maxInputBytes, error);
        if (!metadata) {
            reject(localFailure(ExecutionCode::kInvalidArgument, std::move(error)));
            return;
        }
        if (request->invocation().expected_instance_id() != m_nodeInstanceId ||
            metadata->binding.nodeInstanceId != m_nodeInstanceId ||
            metadata->requesterInstanceId != metadata->binding.controlInstanceId) {
            reject(localFailure(ExecutionCode::kInstanceMismatch, "节点流握手的目的节点或来源控制实例不符"));
            return;
        }
        auto prepared =
            m_tasks.PrepareTask(*metadata, receivedAt + std::chrono::milliseconds(metadata->remainingTimeoutMs));
        if (auto* failure = std::get_if<TaskReport>(&prepared)) {
            reject(std::move(*failure));
            return;
        }
        auto task = std::get<std::shared_ptr<dcp::NodeExecutionService::Task>>(std::move(prepared));
        const auto* operation =
            FindPluginOperation(task->Target().descriptor.operations, metadata->selection.operation);
        TaskStreamContext context;
        context.requestId = metadata->requestId;
        context.selection = metadata->selection;
        context.outputSchema = operation->output;
        context.pluginInstanceId = metadata->binding.pluginInstanceId;
        context.inputBytes = metadata->inputBytes;
        context.maxInputBytes = m_maxInputBytes;
        context.maxResultBytes = metadata->maxResultBytes;
        context.deadline = task->Deadline();
        context.classifyFailure = [task](TaskReport report) { return task->ClassifyFailure(std::move(report)); };
        session = m_relay.Accept(*transport, std::move(context), [task](TaskReport report) {
            task->Complete(std::move(report));
        });
        if (!session || !task->Begin()) {
            reject(localFailure(ExecutionCode::kUnavailable, "节点中转容量不足或任务已经派发"));
            return;
        }
        if (auto failure = m_pluginClient->OpenStream(task->Target(), task->Metadata(), task->Deadline(), *session)) {
            auto classified = task->ClassifyFailure(std::move(*failure));
            reject(classified);
            return;
        }
        if (!session->ConfirmHandshake()) {
            auto failure = localFailure(ExecutionCode::kUnavailable, "两端握手确认前流已关闭");
            reject(failure);
            return;
        }
        response->set_accepted(true);
    } catch (...) {
        reject(localFailure(ExecutionCode::kInternal, "节点流握手发生异常"));
    }
}

void NodeExecutionRpc::SetReady(bool ready) noexcept
{
    m_ready.store(ready, std::memory_order_release);
}

void NodeExecutionRpc::WorkerProbe(
    google::protobuf::RpcController* controller, const node::v8::WorkerProbeRequest* request,
    node::v8::WorkerProbeResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);
    if (request->protocol_version() != protocol::v8::kExecutionProtocolVersion) {
        controller->SetFailed("Worker 探测协议版本不受支持");
        return;
    }
    response->set_instance_id(m_nodeInstanceId);
    response->set_capacity(m_capacity);
    response->set_protocol_version(protocol::v8::kExecutionProtocolVersion);
}

void NodeExecutionRpc::Execute(
    google::protobuf::RpcController* controller, const execution::v8::ExecuteRequest* request,
    execution::v8::ExecuteResponse* response, google::protobuf::Closure* done
)
{
    const auto arrival = node_execution::TimePoint::clock::now();
    brpc::ClosureGuard guard(done);
    std::string error;
    auto invocation = protocol::v8::ReadInvocation(*request, m_maxInputBytes, error);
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
    google::protobuf::RpcController*, const execution::v8::ExecutionControlRequest* request,
    execution::v8::ExecutionControlResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);
    response->set_protocol_version(8);
    const auto taskId =
        request && IsValidUuid(request->task_id()) ? std::optional<std::string>(request->task_id()) : std::nullopt;
    const auto reason = request ? protocol::v8::ReadExecutionCode(request->reason()) : std::nullopt;
    if (!taskId || !reason || request->protocol_version() != 8 || request->expected_instance_id() != m_nodeInstanceId) {
        return;
    }
    response->set_accepted(m_tasks.CancelExecution(*taskId, *reason));
}

void NodeExecutionRpc::QueryExecutionState(
    google::protobuf::RpcController*, const execution::v8::ExecutionControlRequest* request,
    execution::v8::ExecutionStateResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);
    response->set_protocol_version(8);
    const auto taskId =
        request && IsValidUuid(request->task_id()) ? std::optional<std::string>(request->task_id()) : std::nullopt;
    if (!taskId || request->protocol_version() != 8 || request->expected_instance_id() != m_nodeInstanceId) {
        return;
    }
    const auto state = m_tasks.QueryExecutionState(*taskId);
    response->set_known(state.has_value());
    if (state) {
        protocol::v8::WriteExecutionState(*state, response->mutable_state());
    }
}
}  // namespace dcp
