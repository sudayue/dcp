#include "NodeExecutionRpc.h"

#include <chrono>
#include <exception>
#include <limits>
#include <memory>
#include <stdexcept>
#include <utility>

#include <brpc/closure_guard.h>
#include <brpc/controller.h>
#include <brpc/server.h>

#include "ExecutionPublication.h"
#include "NodeExecutionService.h"
#include "dcp/ProtocolVersion.h"
#include "infra/identity/Uuid.h"
#include "infra/log/Log.h"
#include "transport/ExecutionCodec.h"

namespace dcp {
bool NodeExecutionRpc::RegisterServices(brpc::Server& server)
{
    return server.AddService(static_cast<dcp::node::NodeExecutionService*>(this), brpc::SERVER_DOESNT_OWN_SERVICE) ==
               0 &&
           server.AddService(
               static_cast<dcp::execution::ExecutionControlService*>(this), brpc::SERVER_DOESNT_OWN_SERVICE
           ) == 0;
}

using dcp::execution_contract::ExecutionSuccess;
namespace {
using execution_contract::ExecutionCode;
using execution_contract::ExecutionOutcome;

}  // namespace

NodeExecutionRpc::NodeExecutionRpc(
    dcp::NodeExecutionService& tasks, ExecutionPublication& publication, std::string nodeInstanceId,
    std::size_t maxInputSize
)
    : m_tasks(tasks)
    , m_publication(publication)
    , m_relay(TaskRelayOptions{tasks.MaxTaskCount()})
    , m_nodeInstanceId(std::move(nodeInstanceId))
    , m_maxInputSize(maxInputSize)
{
    if (!IsValidUuid(m_nodeInstanceId) || tasks.MaxTaskCount() > std::numeric_limits<std::uint32_t>::max() ||
        maxInputSize == 0 || maxInputSize > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        throw std::invalid_argument("节点实例、会话容量或输入字节上限无效");
    }
}

void NodeExecutionRpc::CloseStreams()
{
    m_relay.Close();
}
bool NodeExecutionRpc::WaitStreamsDrained(std::chrono::milliseconds timeout)
{
    return m_relay.WaitDrained(timeout);
}

void NodeExecutionRpc::PublishTask(
    google::protobuf::RpcController* controller, const dcp::task::TaskAssignment* request,
    dcp::task::BoundTaskResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard completion(done);
    response->Clear();
    auto* transport = dynamic_cast<brpc::Controller*>(controller);
    std::shared_ptr<TaskRelay::Session> session;
    const auto reject = [&](TaskReport rejected) {
        if (session) {
            if (auto classified = session->RejectHandshake(rejected)) {
                rejected = std::move(*classified);
            }
            // 已有终结者时仍回复合法原失败；握手来源可能尚未观察到关闭，不能交付空应答。
        } else if (transport && transport->has_remote_stream()) {
            const auto remaining = request ? request->remaining_timeout() : 1000;
            const auto rejectionTimeoutMs = std::max<std::uint64_t>(1, std::min<std::uint64_t>(remaining, 120000));
            const auto rejectionDeadline =
                std::chrono::steady_clock::now() + std::chrono::milliseconds(rejectionTimeoutMs);
            if (!m_relay.AcceptRejected(*transport, rejectionDeadline)) {
                transport->SetFailed(brpc::EOVERCROWDED, "交付拒绝流容量已满");
                return;
            }
        }
        protocol::WriteExecutionError(
            std::get<execution_contract::ExecutionFailure>(rejected.value), rejected.message, response->mutable_error()
        );
    };
    const auto fail = [&](ExecutionCode code, std::string message) {
        reject(
            {execution_contract::ExecutionFailure{
                 code, {}, std::nullopt, execution_contract::ExecutionFact::kNotStarted
             },
             std::move(message)}
        );
    };
    std::string error;
    auto metadata = request ? protocol::ReadAssignment(*request, error) : std::nullopt;
    if (!transport || !request || !metadata) {
        fail(ExecutionCode::kInvalidArgument, "交付协议、身份或绑定非法：" + error);
        return;
    }
    if (metadata->binding.nodeInstanceId != m_nodeInstanceId) {
        fail(ExecutionCode::kInstanceMismatch, "交付目的节点代次失配");
        return;
    }
    if (!m_publication.IsReady()) {
        fail(ExecutionCode::kUnavailable, "节点未就绪或正在停止交付");
        return;
    }
    const auto inputSize = TaskStream::ReadInputSize(*transport, m_maxInputSize, error);
    if (!inputSize) {
        fail(ExecutionCode::kInvalidArgument, "输入流头非法：" + error);
        return;
    }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(request->remaining_timeout());
    auto prepared = m_publication.PrepareTask(*metadata, *inputSize, deadline);
    if (auto* failure = std::get_if<TaskReport>(&prepared)) {
        reject(std::move(*failure));
        return;
    }
    auto task = std::get<std::shared_ptr<dcp::NodeExecutionService::Task>>(std::move(prepared));
    auto contract = task->Contract();
    TaskRelayCallbacks callbacks;
    callbacks.complete = [](TaskReport) {};
    session = m_relay.Accept(*transport, contract, std::move(callbacks));
    if (!session) {
        fail(ExecutionCode::kUnavailable, "交付流容量不足");
        return;
    }
    auto opened = m_publication.OpenTask(task, *session, std::move(contract));
    if (auto* failure = std::get_if<TaskReport>(&opened)) {
        reject(std::move(*failure));
        return;
    }
    contract = std::get<TaskStreamContract>(std::move(opened));
    if (!session->BindContract(contract) || !session->ConfirmHandshake()) {
        fail(ExecutionCode::kNotDispatched, "交付合同绑定或两端握手失败");
        return;
    }
    const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
                               contract.request.deadline - std::chrono::steady_clock::now()
    )
                               .count();
    if (remaining <= 0) {
        fail(ExecutionCode::kTimeout, "交付握手期限已到");
        return;
    }
    response->set_remaining_timeout(static_cast<std::uint64_t>(remaining));
}

void NodeExecutionRpc::WorkerProbe(
    google::protobuf::RpcController* controller, const dcp::node::WorkerProbeRequest* request,
    dcp::node::WorkerProbeResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);

    response->set_protocol_version(protocol::kRpcVersion);
    if (request->protocol_version() != protocol::kRpcVersion) {
        controller->SetFailed("Worker Probe RPC 协议版本不匹配");
        return;
    }
    response->set_instance_id(m_nodeInstanceId);
    response->set_capacity(static_cast<std::uint32_t>(m_tasks.MaxTaskCount()));
}

void NodeExecutionRpc::CancelExecution(
    google::protobuf::RpcController*, const dcp::execution::CancelExecutionRequest* request,
    dcp::execution::ExecutionControlResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);

    const auto reason = request ? protocol::ReadExecutionCode(request->reason()) : std::nullopt;
    if (!request || !reason || request->expected_instance_id() != m_nodeInstanceId) {
        return;
    }
    response->set_accepted(m_tasks.CancelExecution(request->task_id(), *reason));
}

void NodeExecutionRpc::QueryExecutionState(
    google::protobuf::RpcController*, const dcp::execution::QueryExecutionStateRequest* request,
    dcp::execution::ExecutionStateResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);

    if (!request || request->task_id().empty() || request->expected_instance_id().empty()) {
        protocol::WriteExecutionError(
            {ExecutionCode::kInvalidArgument, {}, {}, execution_contract::ExecutionFact::kMayContinue},
            "执行状态查询缺少任务或实例引用", response->mutable_error()
        );
        return;
    }
    if (request->expected_instance_id() != m_nodeInstanceId) {
        protocol::WriteExecutionError(
            {ExecutionCode::kInstanceMismatch, {}, {}, execution_contract::ExecutionFact::kMayContinue},
            "执行状态查询的接收节点实例不匹配", response->mutable_error()
        );
        return;
    }
    const auto state = m_tasks.QueryExecutionState(request->task_id());
    if (!state) {
        response->set_unknown(true);
    }
    if (state) {
        protocol::WriteExecutionState(*state, response->mutable_state());
    }
}
}  // namespace dcp
