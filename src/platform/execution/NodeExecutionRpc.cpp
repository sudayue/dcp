#include "NodeExecutionRpc.h"

#include <chrono>
#include <exception>
#include <limits>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <utility>

#include <brpc/channel.h>
#include <brpc/closure_guard.h>
#include <brpc/controller.h>
#include <brpc/server.h>

#include "NodeExecutionService.h"
#include "infra/identity/Uuid.h"
#include "infra/log/Log.h"
#include "transport/ExecutionCodec.h"

namespace dcp {
bool NodeExecutionRpc::RegisterServices(brpc::Server& server)
{
    return server.AddService(static_cast<node::v12::NodeExecutionService*>(this), brpc::SERVER_DOESNT_OWN_SERVICE) ==
               0 &&
           server.AddService(
               static_cast<execution::v12::ExecutionControlService*>(this), brpc::SERVER_DOESNT_OWN_SERVICE
           ) == 0;
}

using dcp::execution_contract::ExecutionSuccess;
namespace {
using execution_contract::ExecutionCode;
using execution_contract::ExecutionOutcome;

}  // namespace

NodeExecutionRpc::NodeExecutionRpc(
    dcp::NodeExecutionService& tasks, std::string nodeInstanceId, std::size_t maxInputSize
)
    : m_tasks(tasks)
    , m_relay(TaskRelayOptions{tasks.MaxTaskCount()})
    , m_nodeInstanceId(std::move(nodeInstanceId))
    , m_maxInputSize(maxInputSize)
{
    if (!IsValidUuid(m_nodeInstanceId) || tasks.MaxTaskCount() > std::numeric_limits<std::uint32_t>::max() ||
        tasks.MaxComputeTaskCount() > std::numeric_limits<std::uint32_t>::max() || maxInputSize == 0 ||
        maxInputSize > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        throw std::invalid_argument("Worker 实例、计算容量或输入字节上限无效");
    }
}

namespace {
// 发起 RPC 与安装会话取消端口可能交错；取消先到时记住事实，安装后立即关闭同一会话。
struct DeliveryCancellation
{
    std::mutex mutex;
    bool cancelled = false;
    std::function<void()> cancel;
    void Cancel()
    {
        std::function<void()> closing;
        {
            std::lock_guard<std::mutex> lock(mutex);
            cancelled = true;
            closing = cancel;
        }
        if (closing) {
            closing();
        }
    }
    bool IsCancelled()
    {
        std::lock_guard<std::mutex> lock(mutex);
        return cancelled;
    }
    void Install(std::function<void()> closing)
    {
        bool closeNow;
        {
            std::lock_guard<std::mutex> lock(mutex);
            cancel = closing;
            closeNow = cancelled;
        }
        if (closeNow && closing) {
            closing();
        }
    }
};
}  // namespace

void NodeExecutionRpc::CloseStreams()
{
    m_relay.Close();
}
bool NodeExecutionRpc::WaitStreamsDrained(std::chrono::milliseconds timeout)
{
    return m_relay.WaitDrained(timeout);
}

std::shared_ptr<brpc::Channel> NodeExecutionRpc::CreateChannel(
    const std::string& endpoint, const std::string& instanceId
)
{
    auto channel = std::make_shared<brpc::Channel>();
    brpc::ChannelOptions options;
    options.connection_type = brpc::CONNECTION_TYPE_POOLED;
    // brpc 的底层池独立于 Channel 对象，代次隔离还必须作用于真实连接。
    options.connection_group = instanceId;
    options.connect_timeout_ms = 1000;
    options.timeout_ms = 3000;
    options.max_retry = 0;
    if (channel->Init(endpoint.c_str(), &options) != 0) {
        return {};
    }
    // Channel 只由本次拥有调用持有；准确实例的底层连接池仍可复用，不再维护第二份无界目录。
    return channel;
}

std::variant<TaskStreamContract, TaskReport> NodeExecutionRpc::OpenTask(
    const std::shared_ptr<dcp::NodeExecutionService::Task>& task, TaskRelay::Session& relay, TaskStreamContract contract
)
{
    const auto reject = [](ExecutionCode code, std::string message) {
        return TaskReport{
            execution_contract::ExecutionFailure{
                code, {}, std::nullopt, execution_contract::ExecutionFact::kNotStarted
            },
            std::move(message)
        };
    };
    const bool deliveryObserverInstalled =
        relay.ObserveDelivery([task](TaskReport report) { task->Complete(std::move(report)); });
    if (!deliveryObserverInstalled) {
        return reject(ExecutionCode::kInternal, "任务中转已开放正文或重复设置交付责任");
    }
    const bool resultObserverInstalled =
        relay.ObserveResultReceived([task](TaskReport report) { task->RecordDelivery(std::move(report)); });
    if (!resultObserverInstalled) {
        return reject(ExecutionCode::kInternal, "任务中转已开放正文或重复设置交付责任");
    }
    const bool failurePolicyInstalled =
        relay.SetFailurePolicy([task](TaskReport report) { return task->ClassifyFailure(std::move(report)); });
    if (!failurePolicyInstalled) {
        return reject(ExecutionCode::kInternal, "任务中转已开放正文或重复设置交付责任");
    }
    auto channel = CreateChannel(task->Target().rpcEndpoint, task->Target().instanceId);
    if (!channel) {
        return reject(ExecutionCode::kUnavailable, "无法建立准确插件实例的任务通道");
    }
    brpc::Controller controller;
    const auto started = std::chrono::steady_clock::now();
    const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(task->Deadline() - started).count();
    if (remaining <= 0) {
        return reject(ExecutionCode::kTimeout, "插件任务交付前期限已到");
    }
    const auto handshakeTimeoutMs = static_cast<int>(std::min<std::int64_t>(remaining, 3000));
    controller.set_timeout_ms(handshakeTimeoutMs);
    controller.set_max_retry(0);
    controller.set_backup_request_ms(-1);
    const bool streamBound = relay.Bind(controller);
    if (!streamBound || !m_ready.load(std::memory_order_acquire)) {
        return reject(ExecutionCode::kNotDispatched, "任务已取消、关闭或已交付");
    }
    const bool deliveryStarted = m_tasks.BeginDelivery(task, relay.Cancellation());
    if (!deliveryStarted) {
        return reject(ExecutionCode::kNotDispatched, "任务已取消、关闭或已交付");
    }
    task::v12::TaskAssignment request;
    protocol::v12::WriteAssignment(task->Metadata(), task->Deadline(), &request);
    task::v12::BoundTaskResponse response;
    channel->CallMethod(
        task::v12::PluginExecutionService::descriptor()->FindMethodByName("ExecuteTask"), &controller, &request,
        &response, nullptr
    );
    // 上游握手尚未开放正文，插件不能取得完整输入或执行权，失败具有未启动证明。
    if (controller.Failed()) {
        return task->ClassifyFailure(
            reject(ExecutionCode::kTransportFailure, "插件任务握手失败：" + controller.ErrorText())
        );
    }
    if (response.has_error() == response.has_remaining_timeout()) {
        return task->ClassifyFailure(reject(ExecutionCode::kTransportFailure, "插件任务握手响应组合非法"));
    }
    if (response.has_error()) {
        execution_contract::ExecutionFailure failure;
        std::string message;
        if (!protocol::v12::ReadExecutionError(response.error(), failure, message)) {
            return task->ClassifyFailure(reject(ExecutionCode::kTransportFailure, "插件任务握手错误非法"));
        }
        return TaskReport{std::move(failure), std::move(message)};
    }
    if (response.remaining_timeout() == 0 || response.remaining_timeout() > request.remaining_timeout()) {
        return task->ClassifyFailure(reject(ExecutionCode::kTransportFailure, "插件任务握手期限非法"));
    }
    const auto boundDeadline = std::min(contract.request.deadline, task->Deadline());
    contract.request.deadline = TightenTaskDeadline(boundDeadline, started, response.remaining_timeout());
    if (contract.request.deadline <= std::chrono::steady_clock::now()) {
        return reject(ExecutionCode::kTimeout, "插件任务握手结束时期限已到");
    }
    if (!relay.BindHandshakeContract(contract)) {
        return reject(ExecutionCode::kNotDispatched, "插件任务握手期间合同失效或流已关闭");
    }
    return contract;
}

void NodeExecutionRpc::PublishTask(
    google::protobuf::RpcController* controller, const task::v12::TaskAssignment* request,
    task::v12::BoundTaskResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard completion(done);
    response->Clear();
    auto* transport = dynamic_cast<brpc::Controller*>(controller);
    std::shared_ptr<TaskRelay::Session> session;
    const auto reject = [&](TaskReport rejected) {
        if (session) {
            session->RejectHandshake(rejected);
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
        protocol::v12::WriteExecutionError(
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
    auto metadata = request ? protocol::v12::ReadAssignment(*request, error) : std::nullopt;
    if (!transport || !request || !metadata) {
        fail(ExecutionCode::kInvalidArgument, "交付协议、身份或绑定非法：" + error);
        return;
    }
    if (metadata->binding.nodeInstanceId != m_nodeInstanceId) {
        fail(ExecutionCode::kInstanceMismatch, "交付目的节点代次失配");
        return;
    }
    if (!m_ready.load(std::memory_order_acquire)) {
        fail(ExecutionCode::kUnavailable, "节点未就绪或正在停止交付");
        return;
    }
    const auto inputSize = TaskStream::ReadInputSize(*transport, m_maxInputSize, error);
    if (!inputSize) {
        fail(ExecutionCode::kInvalidArgument, "输入流头非法：" + error);
        return;
    }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(request->remaining_timeout());
    auto prepared = m_tasks.PrepareTask(*metadata, *inputSize, deadline);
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
    auto opened = OpenTask(task, *session, std::move(contract));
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

void NodeExecutionRpc::ExecuteLocal(
    BoundExecution execution, TaskStream& streams, TaskPayloadReceiverFactory receiveResult, TaskDone done
)
{
    auto prepared = m_tasks.PrepareTask(execution.assignment, execution.input.ByteSize(), execution.deadline);
    if (auto* failure = std::get_if<TaskReport>(&prepared)) {
        done({std::get<execution_contract::ExecutionFailure>(std::move(failure->value)), std::move(failure->message)});
        return;
    }
    auto task = std::get<std::shared_ptr<dcp::NodeExecutionService::Task>>(std::move(prepared));
    TaskStreamSourceCallbacks callbacks;
    callbacks.receiveResult = std::move(receiveResult);
    callbacks.classifyFailure = [task](TaskReport report) { return task->ClassifyFailure(std::move(report)); };
    callbacks.resultReceived = [task](TaskReport report) { task->RecordDelivery(std::move(report)); };
    callbacks.complete = [task, done = std::move(done)](TaskOutcome outcome) {
        TaskReport report;
        if (const auto* success = std::get_if<TaskSuccess>(&outcome.value)) {
            report = {
                TaskDelivered{success->resultEncoding, success->result.ByteSize(), success->receipt}, outcome.message
            };
        } else {
            report = {std::get<execution_contract::ExecutionFailure>(outcome.value), outcome.message};
        }
        task->Complete(std::move(report));
        done(std::move(outcome));
    };
    auto channel = CreateChannel(task->Target().rpcEndpoint, task->Target().instanceId);
    auto cancellation = std::make_shared<DeliveryCancellation>();
    if (!channel || !m_ready.load(std::memory_order_acquire)) {
        callbacks.complete(TaskOutcome::Failed(
            ExecutionCode::kNotDispatched, "任务已取消、关闭或通道不可用",
            execution_contract::ExecutionFact::kNotStarted
        ));
        return;
    }
    const bool deliveryStarted = m_tasks.BeginDelivery(task, [cancellation] { cancellation->Cancel(); });
    if (!deliveryStarted || cancellation->IsCancelled()) {
        callbacks.complete(TaskOutcome::Failed(
            ExecutionCode::kNotDispatched, "任务已取消、关闭或通道不可用",
            execution_contract::ExecutionFact::kNotStarted
        ));
        return;
    }
    execution.deadline = task->Deadline();
    auto session = streams.Invoke(
        std::move(channel), *task::v12::PluginExecutionService::descriptor()->FindMethodByName("ExecuteTask"),
        std::move(execution), task->Contract(), std::move(callbacks)
    );
    if (session) {
        cancellation->Install(session->Cancellation());
    }
}

std::variant<TaskStreamContract, TaskReport> NodeExecutionRpc::ExecuteRelay(
    execution_contract::ExecutionAssignment metadata, TaskRelay::Session& relay, TaskStreamContract contract
)
{
    if (!contract.request.inputSize) {
        return TaskReport{
            execution_contract::ExecutionFailure{
                ExecutionCode::kInvalidArgument, {}, std::nullopt, execution_contract::ExecutionFact::kNotStarted
            },
            "任务中转缺少唯一输入流头"
        };
    }
    auto prepared =
        m_tasks.PrepareTask(std::move(metadata), contract.request.inputSize.value(), contract.request.deadline);
    if (auto* failure = std::get_if<TaskReport>(&prepared)) {
        return std::move(*failure);
    }
    auto task = std::get<std::shared_ptr<dcp::NodeExecutionService::Task>>(std::move(prepared));
    return OpenTask(task, relay, std::move(contract));
}

void NodeExecutionRpc::SetReady(bool ready) noexcept
{
    m_ready.store(ready, std::memory_order_release);
}

void NodeExecutionRpc::WorkerProbe(
    google::protobuf::RpcController*, const node::v12::WorkerProbeRequest*, node::v12::WorkerProbeResponse* response,
    google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);

    response->set_instance_id(m_nodeInstanceId);
    response->set_capacity(static_cast<std::uint32_t>(m_tasks.MaxTaskCount()));
    response->set_compute_capacity(static_cast<std::uint32_t>(m_tasks.MaxComputeTaskCount()));
}

void NodeExecutionRpc::CancelExecution(
    google::protobuf::RpcController*, const execution::v12::CancelExecutionRequest* request,
    execution::v12::ExecutionControlResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);

    const auto reason = request ? protocol::v12::ReadExecutionCode(request->reason()) : std::nullopt;
    if (!request || !reason || request->expected_instance_id() != m_nodeInstanceId) {
        return;
    }
    response->set_accepted(m_tasks.CancelExecution(request->task_id(), *reason));
}

void NodeExecutionRpc::QueryExecutionState(
    google::protobuf::RpcController*, const execution::v12::QueryExecutionStateRequest* request,
    execution::v12::ExecutionStateResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);

    if (!request || request->task_id().empty() || request->expected_instance_id().empty()) {
        protocol::v12::WriteExecutionError(
            {ExecutionCode::kInvalidArgument, {}, {}, execution_contract::ExecutionFact::kMayContinue},
            "执行状态查询缺少任务或实例引用", response->mutable_error()
        );
        return;
    }
    if (request->expected_instance_id() != m_nodeInstanceId) {
        protocol::v12::WriteExecutionError(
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
        protocol::v12::WriteExecutionState(*state, response->mutable_state());
    }
}
}  // namespace dcp
