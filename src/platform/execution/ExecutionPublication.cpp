#include "ExecutionPublication.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <utility>

#include <brpc/channel.h>
#include <brpc/controller.h>

#include "ExecutionTransportFailure.h"
#include "task_execution.pb.h"
#include "transport/ExecutionCodec.h"

namespace dcp {
using execution_contract::ExecutionCode;
ExecutionPublication::ExecutionPublication(NodeExecutionService& tasks)
    : m_tasks(tasks)
{
}
std::variant<std::shared_ptr<NodeExecutionService::Task>, TaskReport> ExecutionPublication::PrepareTask(
    execution_contract::ExecutionAssignment metadata, std::size_t inputSize,
    std::chrono::steady_clock::time_point deadline
)
{
    return m_tasks.PrepareTask(std::move(metadata), inputSize, deadline);
}
bool ExecutionPublication::IsReady() const noexcept
{
    return m_ready.load(std::memory_order_acquire);
}

namespace {
TaskReport ClassifyPluginHandshakeFailure(int code, std::string message)
{
    auto failure = ClassifyStreamHandshakeFailure(code, std::move(message), "插件任务流");
    // 尚未开放输入正文，插件不能取得完整输入或执行权；本跳有可信的未启动证明。
    std::get<execution_contract::ExecutionFailure>(failure.outcome.value).fact =
        execution_contract::ExecutionFact::kNotStarted;
    return {
        std::get<execution_contract::ExecutionFailure>(std::move(failure.outcome.value)),
        std::move(failure.outcome.message)
    };
}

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

std::shared_ptr<brpc::Channel> ExecutionPublication::CreateChannel(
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

std::variant<TaskStreamContract, TaskReport> ExecutionPublication::OpenTask(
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
        return ClassifyPluginHandshakeFailure(controller.ErrorCode(), controller.ErrorText());
    }
    if (response.has_error() == response.has_remaining_timeout()) {
        return reject(ExecutionCode::kTransportFailure, "插件任务握手响应组合非法");
    }
    if (response.has_error()) {
        execution_contract::ExecutionFailure failure;
        std::string message;
        if (!protocol::v12::ReadExecutionError(response.error(), failure, message)) {
            return reject(ExecutionCode::kTransportFailure, "插件任务握手错误非法");
        }
        return TaskReport{std::move(failure), std::move(message)};
    }
    if (response.remaining_timeout() == 0 || response.remaining_timeout() > request.remaining_timeout()) {
        return reject(ExecutionCode::kTransportFailure, "插件任务握手期限非法");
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

void ExecutionPublication::ExecuteLocal(
    BoundExecution execution, TaskStream& streams, TaskPayloadReceiverFactory receiveResult, TaskDone done
)
{
    auto prepared = PrepareTask(execution.assignment, execution.input.ByteSize(), execution.deadline);
    if (auto* failure = std::get_if<TaskReport>(&prepared)) {
        done({std::get<execution_contract::ExecutionFailure>(std::move(failure->value)), std::move(failure->message)});
        return;
    }
    auto task = std::get<std::shared_ptr<dcp::NodeExecutionService::Task>>(std::move(prepared));
    TaskStreamSourceCallbacks callbacks;
    callbacks.receiveResult = std::move(receiveResult);
    callbacks.handshakeFailure = [](int code, std::string message) {
        auto failure = ClassifyPluginHandshakeFailure(code, std::move(message));
        return TaskOutcome{
            std::get<execution_contract::ExecutionFailure>(std::move(failure.value)), std::move(failure.message)
        };
    };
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

std::variant<TaskStreamContract, TaskReport> ExecutionPublication::ExecuteRelay(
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
    auto prepared = PrepareTask(std::move(metadata), contract.request.inputSize.value(), contract.request.deadline);
    if (auto* failure = std::get_if<TaskReport>(&prepared)) {
        return std::move(*failure);
    }
    auto task = std::get<std::shared_ptr<dcp::NodeExecutionService::Task>>(std::move(prepared));
    return OpenTask(task, relay, std::move(contract));
}

void ExecutionPublication::SetReady(bool ready) noexcept
{
    m_ready.store(ready, std::memory_order_release);
}

}  // namespace dcp
