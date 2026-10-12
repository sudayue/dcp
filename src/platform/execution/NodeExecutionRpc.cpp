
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
#include <bthread/condition_variable.h>

#include "NodeExecutionService.h"
#include "infra/identity/Uuid.h"
#include "infra/log/Log.h"
#include "transport/ExecutionCodec.h"

namespace dcp {
using dcp::execution_contract::ExecutionSuccess;
namespace {
using execution_contract::ExecutionCode;
using execution_contract::ExecutionOutcome;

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

bool NodeExecutionRpc::ConnectInput(
    const std::string& taskId, const std::string& pluginInstanceId, brpc::Controller& controller
)
{
    std::shared_ptr<Publication> publication;
    {
        std::lock_guard<bthread::Mutex> lock(m_publicationMutex);
        const auto found = m_publications.find(taskId);
        if (found == m_publications.end()) {
            return false;
        }
        publication = found->second;
    }
    if (!m_tasks.ConnectTask(taskId, pluginInstanceId)) {
        return false;
    }
    const bool connected = publication->Connect(controller);
    RemovePublication(taskId, publication);
    return connected;
}

void NodeExecutionRpc::PublishTask(
    google::protobuf::RpcController* controller, const task_stream::v9::TaskStreamOpenRequest* request,
    task_stream::v9::TaskStreamOpenResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard completion(done);
    response->Clear();
    response->set_protocol_version(9);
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
            const auto remaining = request ? request->invocation().call().remaining_timeout_ms() : 1000;
            if (!m_relay.AcceptRejected(
                    *transport, std::chrono::steady_clock::now() + std::chrono::milliseconds(std::max<std::uint64_t>(
                                                                       1, std::min<std::uint64_t>(remaining, 120000)
                                                                   ))
                )) {
                transport->SetFailed(brpc::EOVERCROWDED, "发布拒绝流容量已满");
                return;
            }
        }
        task_stream::v9::DeliveryOutcome report;
        protocol::v9::WriteTaskReport("", {}, {}, {}, rejected, &report);
        *response->mutable_error() = report.error();
    };
    std::string error;
    auto metadata =
        request ? protocol::v9::ReadStreamAuthorization(request->invocation(), m_maxInputBytes, error) : std::nullopt;
    if (!transport || !request || request->protocol_version() != 9 || !metadata ||
        metadata->requesterInstanceId != metadata->binding.controlInstanceId) {
        reject(ExecutionCode::kInvalidArgument, "发布协议、身份或绑定非法：" + error);
        return;
    }
    if (request->invocation().expected_instance_id() != m_nodeInstanceId ||
        metadata->binding.nodeInstanceId != m_nodeInstanceId) {
        reject(ExecutionCode::kInstanceMismatch, "发布目的节点代次失配");
        return;
    }
    if (!m_ready.load(std::memory_order_acquire)) {
        reject(ExecutionCode::kUnavailable, "节点未就绪或正在停止发布");
        return;
    }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(metadata->remainingTimeoutMs);
    auto prepared = m_tasks.PrepareTask(*metadata, deadline);
    if (auto* failure = std::get_if<TaskReport>(&prepared)) {
        reject(failure->Code(), failure->message);
        return;
    }
    auto task = std::get<std::shared_ptr<dcp::NodeExecutionService::Task>>(std::move(prepared));
    const auto* operation = FindPluginOperation(task->Target().descriptor.operations, metadata->selection.operation);
    TaskStreamContext context;
    context.requestId = metadata->requestId;
    context.selection = metadata->selection;
    context.inputEncoding = metadata->inputEncoding;
    context.outputEncoding = operation->outputEncoding;
    context.pluginInstanceId = task->Target().instanceId;
    context.inputBytes = metadata->inputBytes;
    context.maxInputBytes = m_maxInputBytes;
    context.maxResultBytes = metadata->maxResultBytes;
    context.deadline = task->Deadline();
    context.classifyFailure = [task](TaskReport report) { return task->ClassifyFailure(std::move(report)); };
    session = m_relay.Accept(*transport, context, [task](TaskReport report) { task->Complete(std::move(report)); });
    if (session) {
        session->ObserveResultReceived([task](TaskReport report) { task->RecordDelivery(std::move(report)); });
    }
    if (!session) {
        reject(ExecutionCode::kUnavailable, "发布流容量不足");
        return;
    }
    auto publication = std::make_shared<Publication>();
    publication->task = task;
    publication->connect = [session](brpc::Controller& consumer) {
        return session->AcceptConsumer(consumer) && session->ConfirmHandshake();
    };
    publication->cancel = [session] { session->Cancel(); };
    if (!Publish(publication) || !publication->Wait()) {
        publication->Close();
        RemovePublication(metadata->binding.taskId, publication);
        reject(ExecutionCode::kNotDispatched, "发布未接纳或领取前已取消/超期");
        return;
    }
    response->set_accepted(true);
}

void NodeExecutionRpc::PublishLocal(
    execution_contract::ExecutionAuthorization metadata, payload::Payload input,
    std::chrono::steady_clock::time_point deadline, TaskStream& streams, TaskPayloadReceiverFactory receiveResult,
    TaskDone done
)
{
    struct Source
    {
        std::mutex mutex;
        std::optional<payload::Payload> input;
        TaskDone done;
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
                releasing = std::exchange(input, std::nullopt);
                completion = std::exchange(done, {});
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
    TaskStreamContext context;
    context.requestId = metadata.requestId;
    context.selection = metadata.selection;
    context.inputEncoding = metadata.inputEncoding;
    context.outputEncoding =
        FindPluginOperation(task->Target().descriptor.operations, metadata.selection.operation)->outputEncoding;
    context.pluginInstanceId = task->Target().instanceId;
    context.inputBytes = metadata.inputBytes;
    context.maxInputBytes = m_maxInputBytes;
    context.maxResultBytes = metadata.maxResultBytes;
    context.deadline = task->Deadline();
    context.receiveResult = std::move(receiveResult);
    context.classifyFailure = [task](TaskReport report) { return task->ClassifyFailure(std::move(report)); };
    context.resultReceived = [task](TaskReport report) { task->RecordDelivery(std::move(report)); };
    // 完成回调早于流的真实关闭；上下文继续保有节点任务至最后通信尾部。
    context.closed = [task] {};
    auto publication = std::make_shared<Publication>();
    publication->task = task;
    publication->connect = [task, source, context, &streams](brpc::Controller& consumer) mutable {
        auto input = source->TakeInput();
        if (!input) {
            return false;
        }
        auto session = streams.AcceptSource(consumer, context, std::move(*input), [task, source](TaskOutcome outcome) {
            TaskReport report;
            if (const auto* success = std::get_if<TaskSuccess>(&outcome.value)) {
                report = {
                    TaskDelivered{success->resultEncoding, success->result.ByteSize(), success->receipt},
                    outcome.message
                };
            } else {
                report = {std::get<execution_contract::ExecutionFailure>(outcome.value), outcome.message};
            }
            task->Complete(std::move(report));
            source->Complete(std::move(outcome));
        });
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

std::optional<TaskReport> NodeExecutionRpc::PublishRelay(
    execution_contract::ExecutionAuthorization metadata, std::chrono::steady_clock::time_point deadline,
    TaskRelay::Session& relay
)
{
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
    return std::nullopt;
}

void NodeExecutionRpc::SetReady(bool ready) noexcept
{
    m_ready.store(ready, std::memory_order_release);
}

void NodeExecutionRpc::WorkerProbe(
    google::protobuf::RpcController* controller, const node::v9::WorkerProbeRequest* request,
    node::v9::WorkerProbeResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);
    if (request->protocol_version() != protocol::v9::kExecutionProtocolVersion) {
        controller->SetFailed("Worker 探测协议版本不受支持");
        return;
    }
    response->set_instance_id(m_nodeInstanceId);
    response->set_capacity(m_capacity);
    response->set_protocol_version(protocol::v9::kExecutionProtocolVersion);
}

void NodeExecutionRpc::CancelExecution(
    google::protobuf::RpcController*, const execution::v9::ExecutionControlRequest* request,
    execution::v9::ExecutionControlResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);
    response->set_protocol_version(9);
    const auto taskId =
        request && IsValidUuid(request->task_id()) ? std::optional<std::string>(request->task_id()) : std::nullopt;
    const auto reason = request ? protocol::v9::ReadExecutionCode(request->reason()) : std::nullopt;
    if (!taskId || !reason || request->protocol_version() != 9 || request->expected_instance_id() != m_nodeInstanceId) {
        return;
    }
    response->set_accepted(m_tasks.CancelExecution(*taskId, *reason));
}

void NodeExecutionRpc::QueryExecutionState(
    google::protobuf::RpcController*, const execution::v9::ExecutionControlRequest* request,
    execution::v9::ExecutionStateResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard guard(done);
    response->set_protocol_version(9);
    const auto taskId =
        request && IsValidUuid(request->task_id()) ? std::optional<std::string>(request->task_id()) : std::nullopt;
    if (!taskId || request->protocol_version() != 9 || request->expected_instance_id() != m_nodeInstanceId) {
        return;
    }
    const auto state = m_tasks.QueryExecutionState(*taskId);
    response->set_known(state.has_value());
    if (state) {
        protocol::v9::WriteExecutionState(*state, response->mutable_state());
    }
}
}  // namespace dcp
