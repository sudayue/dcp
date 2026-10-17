
#include "NodeExecutionRpc.h"

#include <chrono>
#include <ctime>
#include <exception>
#include <limits>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <utility>

#include <brpc/closure_guard.h>
#include <brpc/controller.h>
#include <brpc/server.h>
#include <bthread/condition_variable.h>

#include "NodeExecutionService.h"
#include "infra/identity/Uuid.h"
#include "infra/log/Log.h"
#include "transport/ExecutionCodec.h"

namespace dcp {
bool NodeExecutionRpc::RegisterServices(brpc::Server& server)
{
    return server.AddService(static_cast<node::v11::NodeExecutionService*>(this), brpc::SERVER_DOESNT_OWN_SERVICE) ==
               0 &&
           server.AddService(
               static_cast<execution::v11::ExecutionControlService*>(this), brpc::SERVER_DOESNT_OWN_SERVICE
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
    , m_capacity(static_cast<std::uint32_t>(tasks.MaxTaskCount()))
    , m_maxInputSize(maxInputSize)
{
    if (!IsValidUuid(m_nodeInstanceId) || tasks.MaxTaskCount() > std::numeric_limits<std::uint32_t>::max() ||
        maxInputSize == 0 || maxInputSize > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        throw std::invalid_argument("Worker 实例、计算容量或输入字节上限无效");
    }
}

struct NodeExecutionRpc::Publication
{
    enum class State
    {
        kQueued,
        kConnecting,
        kConnected,
        kClosed
    };
    std::shared_ptr<dcp::NodeExecutionService::Task> task;
    std::function<bool(brpc::Controller&)> connect;
    std::function<void()> cancel;
    bthread::Mutex mutex;
    bthread::ConditionVariable changed;
    State state = State::kQueued;

    void Close()
    {
        std::function<void()> closing;
        std::function<bool(brpc::Controller&)> releasing;
        {
            std::lock_guard<bthread::Mutex> lock(mutex);
            if (state == State::kClosed || state == State::kConnected) {
                return;
            }
            state = State::kClosed;
            closing = std::move(cancel);
            releasing = std::move(connect);
            changed.notify_all();
        }
        releasing = {};
        if (closing) {
            try {
                closing();
            } catch (...) {
                ERRLOG("发布取消通知异常，保留退出账本");
            }
        }
    }
    bool Connect(brpc::Controller& controller)
    {
        std::function<bool(brpc::Controller&)> opening;
        {
            std::lock_guard<bthread::Mutex> lock(mutex);
            if (state != State::kQueued || !connect) {
                return false;
            }
            state = State::kConnecting;
            opening = std::move(connect);
        }
        bool connected = false;
        try {
            connected = opening(controller);
        } catch (...) {
            connected = false;
        }
        {
            std::lock_guard<bthread::Mutex> lock(mutex);
            if (state == State::kConnecting) {
                state = connected ? State::kConnected : State::kClosed;
            }
            connected = state == State::kConnected;
            changed.notify_all();
        }
        return connected;
    }
    bool Wait()
    {
        const auto deadline = task->Deadline();
        std::unique_lock<bthread::Mutex> lock(mutex);
        while ((state == State::kQueued || state == State::kConnecting) && std::chrono::steady_clock::now() < deadline
        ) {
            const auto remaining =
                std::max(deadline - std::chrono::steady_clock::now(), std::chrono::steady_clock::duration::zero());
            const auto due = std::chrono::system_clock::now() + remaining;
            const auto seconds = std::chrono::time_point_cast<std::chrono::seconds>(due);
            const timespec expiry{
                static_cast<time_t>(seconds.time_since_epoch().count()),
                static_cast<long>(std::chrono::duration_cast<std::chrono::nanoseconds>(due - seconds).count())
            };
            changed.wait_until(lock, expiry);
        }
        return state == State::kConnected;
    }
};

void NodeExecutionRpc::CloseStreams()
{
    std::map<std::string, std::shared_ptr<Publication>> closing;
    {
        std::lock_guard<bthread::Mutex> lock(m_publicationMutex);
        closing.swap(m_publications);
    }
    for (auto& [id, publication] : closing) {
        (void)id;
        publication->Close();
    }
    m_relay.Close();
}
bool NodeExecutionRpc::WaitStreamsDrained(std::chrono::milliseconds timeout)
{
    return m_relay.WaitDrained(timeout);
}
bool NodeExecutionRpc::Publish(const std::shared_ptr<Publication>& publication)
{
    const auto& id = publication->task->Metadata().binding.taskId;
    {
        std::lock_guard<bthread::Mutex> lock(m_publicationMutex);
        if (!m_ready.load(std::memory_order_acquire) || m_publications.size() >= m_capacity ||
            !m_publications.emplace(id, publication).second) {
            return false;
        }
    }
    std::weak_ptr<Publication> pending = publication;
    // 发布只进入待领取状态；一次输入连接权由 ConnectTask 在领取后消费。
    if (!m_tasks.PublishTask(publication->task, [this, id, pending] {
            if (auto current = pending.lock()) {
                current->Close();
                RemovePublication(id, current);
            }
        })) {
        RemovePublication(id, publication);
        return false;
    }
    return true;
}

void NodeExecutionRpc::RemovePublication(const std::string& taskId, const std::shared_ptr<Publication>& publication)
{
    std::lock_guard<bthread::Mutex> lock(m_publicationMutex);
    const auto found = m_publications.find(taskId);
    if (found != m_publications.end() && found->second == publication) {
        m_publications.erase(found);
    }
}

std::optional<std::chrono::steady_clock::time_point> NodeExecutionRpc::ConnectInput(
    const std::string& taskId, const std::string& pluginInstanceId, brpc::Controller& controller
)
{
    std::shared_ptr<Publication> publication;
    {
        std::lock_guard<bthread::Mutex> lock(m_publicationMutex);
        const auto found = m_publications.find(taskId);
        if (found == m_publications.end()) {
            return std::nullopt;
        }
        publication = found->second;
    }
    if (!m_tasks.ConnectTask(taskId, pluginInstanceId)) {
        return std::nullopt;
    }
    const bool connected = publication->Connect(controller);
    RemovePublication(taskId, publication);
    if (!connected) {
        return std::nullopt;
    }
    return publication->task->Deadline();
}

void NodeExecutionRpc::PublishTask(
    google::protobuf::RpcController* controller, const task::v11::TaskAssignment* request,
    task::v11::BoundTaskResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard completion(done);
    response->Clear();

    auto* transport = dynamic_cast<brpc::Controller*>(controller);
    std::shared_ptr<TaskRelay::Session> session;
    const auto reject = [&](ExecutionCode code, std::string message) {
        const TaskReport rejected{
            execution_contract::ExecutionFailure{
                code, {}, std::nullopt, execution_contract::ExecutionFact::kNotStarted
            },
            std::move(message)
        };
        if (session) {
            session->RejectHandshake(rejected);
        } else if (transport && transport->has_remote_stream()) {
            const auto remaining = request ? request->remaining_timeout() : 1000;
            if (!m_relay.AcceptRejected(
                    *transport, std::chrono::steady_clock::now() + std::chrono::milliseconds(std::max<std::uint64_t>(
                                                                       1, std::min<std::uint64_t>(remaining, 120000)
                                                                   ))
                )) {
                transport->SetFailed(brpc::EOVERCROWDED, "发布拒绝流容量已满");
                return;
            }
        }
        task::v11::DeliveryOutcome report;
        protocol::v11::WriteTaskReport("", {}, {}, {}, rejected, &report);
        *response->mutable_error() = report.error();
    };
    std::string error;
    auto metadata = request ? protocol::v11::ReadAssignment(*request, m_maxInputSize, error) : std::nullopt;
    if (!transport || !request || !metadata) {
        reject(ExecutionCode::kInvalidArgument, "发布协议、身份或绑定非法：" + error);
        return;
    }
    if (request->binding().node_instance_id() != m_nodeInstanceId ||
        metadata->binding.nodeInstanceId != m_nodeInstanceId) {
        reject(ExecutionCode::kInstanceMismatch, "发布目的节点代次失配");
        return;
    }
    if (!m_ready.load(std::memory_order_acquire)) {
        reject(ExecutionCode::kUnavailable, "节点未就绪或正在停止发布");
        return;
    }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(request->remaining_timeout());
    auto prepared = m_tasks.PrepareTask(*metadata, deadline);
    if (auto* failure = std::get_if<TaskReport>(&prepared)) {
        reject(failure->Code(), failure->message);
        return;
    }
    auto task = std::get<std::shared_ptr<dcp::NodeExecutionService::Task>>(std::move(prepared));
    const auto* operation = FindPluginOperation(task->Target().descriptor.operations, metadata->selection.operation);
    TaskStreamContract contract;
    contract.request.requestId = metadata->requestId;
    contract.selection = metadata->selection;
    contract.inputEncoding = operation->inputEncoding;
    contract.outputEncoding = operation->outputEncoding;
    contract.pluginInstanceId = task->Target().instanceId;
    contract.request.inputSize = metadata->inputSize;
    contract.request.maxInputSize = m_maxInputSize;
    contract.request.maxResultSize = metadata->maxResultSize;
    contract.request.deadline = task->Deadline();
    TaskRelayCallbacks callbacks;
    callbacks.classifyFailure = [task](TaskReport report) { return task->ClassifyFailure(std::move(report)); };
    callbacks.complete = [task](TaskReport report) { task->Complete(std::move(report)); };
    callbacks.resultReceived = [task](TaskReport report) { task->RecordDelivery(std::move(report)); };
    session = m_relay.Accept(*transport, contract, std::move(callbacks));
    if (!session) {
        reject(ExecutionCode::kUnavailable, "发布流容量不足");
        return;
    }
    auto publication = std::make_shared<Publication>();
    publication->task = task;
    publication->connect = [session, contract](brpc::Controller& consumer) {
        return session->BindContract(contract) && session->AcceptConsumer(consumer) && session->ConfirmHandshake();
    };
    publication->cancel = [session] { session->Cancel(); };
    if (!Publish(publication) || !publication->Wait()) {
        publication->Close();
        RemovePublication(metadata->binding.taskId, publication);
        reject(ExecutionCode::kNotDispatched, "发布未接纳或领取前已取消/超期");
        return;
    }
    const auto remaining =
        std::chrono::duration_cast<std::chrono::milliseconds>(task->Deadline() - std::chrono::steady_clock::now())
            .count();
    if (remaining <= 0) {
        reject(ExecutionCode::kTimeout, "发布握手期限已到");
        return;
    }
    response->set_remaining_timeout(static_cast<std::uint64_t>(remaining));
}

void NodeExecutionRpc::PublishLocal(
    execution_contract::ExecutionAssignment metadata, payload::Payload input,
    std::chrono::steady_clock::time_point deadline, TaskStream& streams, TaskPayloadReceiverFactory receiveResult,
    TaskDone done
)
{
    struct Source
    {
        std::mutex mutex;
        std::optional<payload::Payload> input;
        TaskDone done;
        bool completed = false;
        std::optional<payload::Payload> TakeInput()
        {
            std::lock_guard<std::mutex> lock(mutex);
            return std::exchange(input, std::nullopt);
        }
        void Complete(TaskOutcome outcome)
        {
            TaskDone completion;
            std::optional<payload::Payload> releasing;
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (completed) {
                    return;
                }
                completed = true;
                releasing = std::exchange(input, std::nullopt);
                // 完成权独立于回调捕获；源会话仍借用这些资源到真实通信尾部。
                completion = done;
            }
            releasing.reset();
            if (completion) {
                completion(std::move(outcome));
            }
        }
    };
    auto prepared = m_tasks.PrepareTask(metadata, deadline);
    if (auto* failure = std::get_if<TaskReport>(&prepared)) {
        done({std::get<execution_contract::ExecutionFailure>(std::move(failure->value)), std::move(failure->message)});
        return;
    }
    auto task = std::get<std::shared_ptr<dcp::NodeExecutionService::Task>>(std::move(prepared));
    auto source = std::make_shared<Source>();
    source->input.emplace(std::move(input));
    source->done = std::move(done);
    TaskStreamContract contract;
    contract.request.requestId = metadata.requestId;
    contract.selection = metadata.selection;
    contract.inputEncoding =
        FindPluginOperation(task->Target().descriptor.operations, metadata.selection.operation)->inputEncoding;
    contract.outputEncoding =
        FindPluginOperation(task->Target().descriptor.operations, metadata.selection.operation)->outputEncoding;
    contract.pluginInstanceId = task->Target().instanceId;
    contract.request.inputSize = metadata.inputSize;
    contract.request.maxInputSize = m_maxInputSize;
    contract.request.maxResultSize = metadata.maxResultSize;
    contract.request.deadline = task->Deadline();
    TaskStreamSourceCallbacks callbacks;
    callbacks.receiveResult = std::move(receiveResult);
    callbacks.classifyFailure = [task](TaskReport report) { return task->ClassifyFailure(std::move(report)); };
    callbacks.resultReceived = [task](TaskReport report) { task->RecordDelivery(std::move(report)); };
    callbacks.complete = [task, source](TaskOutcome outcome) {
        TaskReport report;
        if (const auto* success = std::get_if<TaskSuccess>(&outcome.value)) {
            report = {
                TaskDelivered{success->resultEncoding, success->result.ByteSize(), success->receipt}, outcome.message
            };
        } else {
            report = {std::get<execution_contract::ExecutionFailure>(outcome.value), outcome.message};
        }
        task->Complete(std::move(report));
        source->Complete(std::move(outcome));
    };
    auto publication = std::make_shared<Publication>();
    publication->task = task;
    publication->connect = [source, contract, callbacks = std::move(callbacks),
                            &streams](brpc::Controller& consumer) mutable {
        auto input = source->TakeInput();
        if (!input) {
            return false;
        }
        auto session = streams.AcceptSource(consumer, contract, std::move(*input), callbacks);
        if (!session) {
            return false;
        }
        session->StartInput();
        return true;
    };
    publication->cancel = [task, source] {
        auto failed = TaskOutcome::Failed(
            ExecutionCode::kNotDispatched, "领取前发布已取消或关闭", execution_contract::ExecutionFact::kNotStarted
        );
        task->Complete({std::get<execution_contract::ExecutionFailure>(failed.value), failed.message});
        source->Complete(std::move(failed));
    };
    if (!Publish(publication)) {
        publication->Close();
    }
}

std::variant<TaskStreamContract, TaskReport> NodeExecutionRpc::PublishRelay(
    execution_contract::ExecutionAssignment metadata, TaskRelay::Session& relay, TaskStreamContract contract
)
{
    const auto deadline = contract.request.deadline;
    auto prepared = m_tasks.PrepareTask(metadata, deadline);
    if (auto* failure = std::get_if<TaskReport>(&prepared)) {
        return std::move(*failure);
    }
    auto task = std::get<std::shared_ptr<dcp::NodeExecutionService::Task>>(std::move(prepared));
    auto publication = std::make_shared<Publication>();
    publication->task = task;
    relay.ObserveDelivery([task](TaskReport report) { task->Complete(std::move(report)); });
    relay.ObserveResultReceived([task](TaskReport report) { task->RecordDelivery(std::move(report)); });
    if (!relay.SetFailurePolicy([task](TaskReport report) { return task->ClassifyFailure(std::move(report)); })) {
        return TaskReport::Failed(ExecutionCode::kInternal, "本机子发布不能重复设置失败政策");
    }
    publication->connect = [&relay](brpc::Controller& consumer) { return relay.AcceptConsumer(consumer); };
    // 接纳方保持 relay 到本次有界等待结束；不捕获外部 Controller 或响应指针。
    if (!Publish(publication) || !publication->Wait()) {
        publication->Close();
        RemovePublication(metadata.binding.taskId, publication);
        return TaskReport{
            execution_contract::ExecutionFailure{
                ExecutionCode::kNotDispatched, {}, std::nullopt, execution_contract::ExecutionFact::kNotStarted
            },
            "子发布领取前已关闭或超期"
        };
    }
    return contract;
}

void NodeExecutionRpc::SetReady(bool ready) noexcept
{
    m_ready.store(ready, std::memory_order_release);
}

void NodeExecutionRpc::WorkerProbe(
    google::protobuf::RpcController*, const node::v11::WorkerProbeRequest*, node::v11::WorkerProbeResponse* response,
    google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);

    response->set_instance_id(m_nodeInstanceId);
    response->set_capacity(m_capacity);
}

void NodeExecutionRpc::CancelExecution(
    google::protobuf::RpcController*, const execution::v11::CancelExecutionRequest* request,
    execution::v11::ExecutionControlResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);

    const auto taskId =
        request && IsValidUuid(request->task_id()) ? std::optional<std::string>(request->task_id()) : std::nullopt;
    const auto reason = request ? protocol::v11::ReadExecutionCode(request->reason()) : std::nullopt;
    if (!taskId || !reason || request->expected_instance_id() != m_nodeInstanceId) {
        return;
    }
    response->set_accepted(m_tasks.CancelExecution(*taskId, *reason));
}

void NodeExecutionRpc::QueryExecutionState(
    google::protobuf::RpcController*, const execution::v11::QueryExecutionStateRequest* request,
    execution::v11::ExecutionStateResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);

    const auto taskId =
        request && IsValidUuid(request->task_id()) ? std::optional<std::string>(request->task_id()) : std::nullopt;
    if (!taskId || !IsValidUuid(request->expected_instance_id())) {
        protocol::v11::WriteExecutionError(
            {ExecutionCode::kInvalidArgument, {}, {}, execution_contract::ExecutionFact::kMayContinue},
            "执行状态查询缺少合法任务或实例 UUID", response->mutable_error()
        );
        return;
    }
    if (request->expected_instance_id() != m_nodeInstanceId) {
        protocol::v11::WriteExecutionError(
            {ExecutionCode::kInstanceMismatch, {}, {}, execution_contract::ExecutionFact::kMayContinue},
            "执行状态查询的接收节点实例不匹配", response->mutable_error()
        );
        return;
    }
    const auto state = m_tasks.QueryExecutionState(*taskId);
    if (!state) {
        response->set_unknown(true);
    }
    if (state) {
        protocol::v11::WriteExecutionState(*state, response->mutable_state());
    }
}
}  // namespace dcp
