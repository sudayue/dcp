#include "PluginTaskSubscription.h"

#include <algorithm>
#include <condition_variable>
#include <limits>
#include <map>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <utility>

#include <brpc/channel.h>
#include <brpc/controller.h>

#include "PluginRuntime.h"
#include "PluginShutdown.h"
#include "infra/identity/Uuid.h"
#include "infra/log/Log.h"
#include "task_v9.pb.h"
#include "transport/ExecutionCodec.h"
#include "transport/TaskStream.h"

namespace dcp::plugin {
namespace {
using Clock = std::chrono::steady_clock;
constexpr std::uint32_t kProtocolVersion = protocol::v9::kExecutionProtocolVersion;

}  // namespace

struct PluginTaskSubscription::State final : std::enable_shared_from_this<State>
{
    enum class Delivery
    {
        kReceiving,
        kAwaitAcknowledgement,
        kReportPending,
        kQueryPending,
        kResolved
    };
    enum class Rpc
    {
        kNone,
        kFetching,
        kConnecting,
        kReporting
    };
    struct Transfer
    {
        execution_contract::ExecutionAuthorization metadata;
        PayloadEncoding outputEncoding;
        Clock::time_point deadline;
        Clock::time_point retryAt = Clock::time_point::min();
        Delivery delivery = Delivery::kReceiving;
        // 通信关闭独立于业务返回和结果确认；真实算法退出由 Runtime/Tracker 维护。
        bool closed = false;
        bool acknowledged = false;
        std::optional<TaskReport> result;
    };

    State(PluginRuntime& runtime, std::shared_ptr<TaskStream> streams, PluginTaskSubscriptionOptions options)
        : runtime(runtime)
        , streams(std::move(streams))
        , options(std::move(options))
    {
        brpc::ChannelOptions channelOptions;
        channelOptions.protocol = "baidu_std";
        channelOptions.max_retry = 0;
        channelOptions.backup_request_ms = -1;
        channelOptions.timeout_ms = static_cast<int>(this->options.rpcTimeout.count());
        if (channel.Init(this->options.platformEndpoint.c_str(), &channelOptions) != 0) {
            throw std::invalid_argument("插件订阅节点通道初始化失败");
        }
    }

    int Timeout(std::chrono::milliseconds requested) const
    {
        const auto stopDeadline = options.shutdown->Deadline();
        if (stopDeadline != Clock::time_point::max()) {
            requested =
                std::min(requested, std::chrono::duration_cast<std::chrono::milliseconds>(stopDeadline - Clock::now()));
        }
        return static_cast<int>(std::max<std::int64_t>(1, requested.count()));
    }
    bool BeginRpc(brpc::Controller& controller, Rpc kind)
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (fetchClosed && (kind == Rpc::kFetching || kind == Rpc::kConnecting)) {
            return false;
        }
        rpc = kind;
        callId = controller.call_id();
        return true;
    }
    void EndRpc()
    {
        std::lock_guard<std::mutex> lock(mutex);
        rpc = Rpc::kNone;
        callId.reset();
        changed.notify_all();
    }
    void Wake()
    {
        std::lock_guard<std::mutex> lock(mutex);
        changed.notify_all();
    }
    void Retire(const std::shared_ptr<Transfer>& transfer)
    {
        if (transfer->closed && transfer->delivery == Delivery::kResolved) {
            transfers.erase(transfer->metadata.binding.taskId);
            changed.notify_all();
        }
    }
    void Returned(const std::shared_ptr<Transfer>& transfer, TaskReport report)
    {
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (transfer->delivery == Delivery::kResolved || transfer->acknowledged) {
                return;
            }
            transfer->result = std::move(report);
            transfer->delivery = transfer->closed ? Delivery::kQueryPending : Delivery::kAwaitAcknowledgement;
        }
        Wake();
    }
    void Acknowledged(const std::shared_ptr<Transfer>& transfer)
    {
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (transfer->delivery == Delivery::kResolved || !transfer->result) {
                return;
            }
            transfer->acknowledged = true;
            transfer->delivery = Delivery::kReportPending;
        }
        Wake();
    }
    void Closed(const std::shared_ptr<Transfer>& transfer)
    {
        {
            std::lock_guard<std::mutex> lock(mutex);
            transfer->closed = true;
            if (transfer->delivery == Delivery::kReceiving) {
                transfer->delivery = Delivery::kResolved;
            } else if (transfer->delivery == Delivery::kAwaitAcknowledgement) {
                transfer->delivery = Delivery::kQueryPending;
            }
            Retire(transfer);
        }
        Wake();
    }
    void Fetch()
    {
        const bool queryOffer = pendingFetchId.has_value();
        if (!pendingFetchId) {
            pendingFetchId = GenerateUuidV4();
        }
        auto fetchWait = options.fetchWait;
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (!transfers.empty()) {
                // 活跃任务的结果确认由同一线程处理；缩短等待而不取消仍可能领取任务的 RPC。
                fetchWait = std::min(fetchWait, std::chrono::milliseconds(20));
            }
        }
        task::v9::FetchTaskRequest request;
        request.set_protocol_version(kProtocolVersion);
        request.set_plugin_instance_id(options.instanceId);
        request.set_plugin_endpoint(options.pluginEndpoint);
        request.set_fetch_id(pendingFetchId.value());
        request.set_expected_node_instance_id(nodeInstanceId);
        request.set_wait_timeout_ms(static_cast<std::uint32_t>(fetchWait.count()));
        task::v9::FetchTaskResponse response;
        brpc::Controller controller;
        controller.set_timeout_ms(Timeout(fetchWait + options.rpcTimeout));
        if (!BeginRpc(controller, Rpc::kFetching)) {
            return;
        }
        task::v9::TaskInvocationService_Stub stub(&channel);
        if (queryOffer) {
            stub.QueryTaskOffer(&controller, &request, &response, nullptr);
        } else {
            stub.FetchTask(&controller, &request, &response, nullptr);
        }
        EndRpc();
        if (controller.Failed() || response.protocol_version() != kProtocolVersion ||
            !IsValidUuid(response.node_instance_id())) {
            Backoff();
            return;
        }
        nodeInstanceId = response.node_instance_id();
        if ((response.has_error() && response.has_task()) ||
            (response.fetch_pending() && (response.has_error() || response.has_task()))) {
            Backoff();
            return;
        }
        if (response.fetch_pending()) {
            // 原 RPC 仍在节点等待，只有查询同一领取关联，不再创建新的等待或投递。
            Backoff();
            return;
        }
        if (response.has_error()) {
            task_stream::v9::DeliveryOutcome encoded;
            encoded.set_protocol_version(kProtocolVersion);
            encoded.set_request_id(pendingFetchId.value());
            *encoded.mutable_error() = response.error();
            auto status = protocol::v9::TaskReportReadStatus::kInvalid;
            protocol::v9::ReadTaskReport(
                encoded, pendingFetchId.value(), {}, PayloadEncoding::kUnspecified, 0, &status
            );
            if (status == protocol::v9::TaskReportReadStatus::kValid) {
                pendingFetchId.reset();
            }
            Backoff();
            return;
        }
        if (!response.has_task()) {
            pendingFetchId.reset();
            Backoff(std::min(options.retryBackoff, fetchWait));
            return;
        }
        std::string error;
        const auto maxInputBytes = runtime.Advertisement().definition.limits.maxInputBytes;
        auto metadata = protocol::v9::ReadStreamAuthorization(response.task(), maxInputBytes, error);
        auto encoding = protocol::v9::ReadPayloadEncoding(response.output_encoding());
        if (!metadata || !encoding || response.task().expected_instance_id() != options.instanceId ||
            metadata->binding.pluginInstanceId != options.instanceId ||
            metadata->binding.nodeInstanceId != nodeInstanceId || metadata->requesterInstanceId != nodeInstanceId) {
            ERRLOG("插件领取的任务绑定或编码非法：%s", error.c_str());
            Backoff();
            return;
        }
        const auto* operation =
            FindPluginOperation(runtime.Advertisement().definition.operations, metadata->selection.operation);
        if (!operation || operation->outputEncoding != *encoding ||
            operation->inputEncoding != metadata->inputEncoding) {
            ERRLOG("插件领取的操作编码与本实例发布不一致");
            Backoff();
            return;
        }
        pendingFetchId.reset();
        auto transfer = std::make_shared<Transfer>();
        transfer->metadata = std::move(*metadata);
        transfer->outputEncoding = *encoding;
        // 长轮询等待不消耗尚未发布任务的预算；一次冻结本地期限，执行授权再核对节点权威期限。
        transfer->deadline = Clock::now() + std::chrono::milliseconds(transfer->metadata.remainingTimeoutMs);
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (fetchClosed || !transfers.emplace(transfer->metadata.binding.taskId, transfer).second) {
                return;
            }
        }
        ConnectInput(transfer);
    }
    void ConnectInput(const std::shared_ptr<Transfer>& transfer)
    {
        auto prepared = runtime.PrepareTask(transfer->metadata, transfer->deadline);
        std::shared_ptr<PluginRuntime::Task> task;
        std::shared_ptr<TaskOutcome> rejection;
        if (auto* accepted = std::get_if<std::shared_ptr<PluginRuntime::Task>>(&prepared)) {
            task = std::move(*accepted);
        } else {
            rejection = std::make_shared<TaskOutcome>(std::move(std::get<TaskOutcome>(prepared)));
        }
        TaskStreamContext context;
        context.requestId = transfer->metadata.requestId;
        context.selection = transfer->metadata.selection;
        context.inputEncoding = transfer->metadata.inputEncoding;
        context.outputEncoding = transfer->outputEncoding;
        context.pluginInstanceId = options.instanceId;
        context.inputBytes = transfer->metadata.inputBytes;
        context.maxInputBytes = transfer->metadata.inputBytes == 0 ? 1 : transfer->metadata.inputBytes;
        context.maxResultBytes = transfer->metadata.maxResultBytes;
        context.deadline = task ? task->Deadline() : transfer->deadline;
        if (rejection) {
            context.admitInput = [rejection](std::size_t) -> std::optional<execution_contract::ExecutionFailure> {
                return std::get<execution_contract::ExecutionFailure>(rejection->value);
            };
        }
        context.resultConfirmed = [state = shared_from_this(), transfer] { state->Acknowledged(transfer); };
        context.resultReady = [state = shared_from_this(), transfer](TaskReport report) {
            state->Returned(transfer, std::move(report));
        };
        context.closed = [state = shared_from_this(), transfer] { state->Closed(transfer); };
        brpc::Controller controller;
        controller.set_timeout_ms(
            Timeout(std::chrono::duration_cast<std::chrono::milliseconds>(context.deadline - Clock::now()))
        );
        auto session = streams->CreateReceiver(
            controller, std::move(context),
            [task, rejection](TaskRequest input, TaskDone done) {
                if (task) {
                    task->Execute(std::move(input.input), std::move(done));
                } else {
                    done({std::get<execution_contract::ExecutionFailure>(rejection->value), rejection->message});
                }
            }
        );
        if (!session) {
            Closed(transfer);
            return;
        }
        task_stream::v9::TaskStreamOpenRequest request;
        request.set_protocol_version(kProtocolVersion);
        auto invocation = transfer->metadata;
        invocation.requesterInstanceId = options.instanceId;
        protocol::v9::WriteStreamAuthorization(
            invocation, transfer->metadata.binding.nodeInstanceId, request.mutable_invocation()
        );
        task_stream::v9::TaskStreamOpenResponse response;
        if (!BeginRpc(controller, Rpc::kConnecting)) {
            session->FailHandshake("插件订阅正在停止输入握手");
            return;
        }
        task::v9::TaskInvocationService_Stub stub(&channel);
        stub.FetchTaskStream(&controller, &request, &response, nullptr);
        EndRpc();
        if (controller.Failed() || response.protocol_version() != kProtocolVersion || !response.accepted() ||
            response.has_error()) {
            session->FailHandshake("插件领取输入握手失败：" + controller.ErrorText());
        }
    }
    void Confirm(const std::shared_ptr<Transfer>& transfer, Delivery pending)
    {
        bool resolved = false;
        bool retryReport = false;
        bool acknowledged = false;
        std::optional<TaskReport> result;
        {
            std::lock_guard<std::mutex> lock(mutex);
            acknowledged = transfer->acknowledged;
            result = transfer->result;
        }
        brpc::Controller controller;
        controller.set_timeout_ms(Timeout(options.rpcTimeout));
        BeginRpc(controller, Rpc::kReporting);
        task::v9::TaskInvocationService_Stub stub(&channel);
        if (pending == Delivery::kReportPending) {
            if (!result) {
                throw std::logic_error("结果确认记录缺少已返回的有限元数据");
            }
            task::v9::ReportTaskResultRequest request;
            request.set_protocol_version(kProtocolVersion);
            request.set_task_id(transfer->metadata.binding.taskId);
            request.set_plugin_instance_id(options.instanceId);
            request.set_expected_node_instance_id(transfer->metadata.binding.nodeInstanceId);
            protocol::v9::WriteTaskReport(
                transfer->metadata.requestId, transfer->metadata.selection, transfer->outputEncoding,
                options.instanceId, *result, request.mutable_outcome()
            );
            execution::v9::ExecutionControlResponse response;
            stub.ReportTaskResult(&controller, &request, &response, nullptr);
            resolved = !controller.Failed() && response.protocol_version() == kProtocolVersion && response.accepted();
        } else {
            task::v9::QueryTaskDeliveryRequest request;
            request.set_protocol_version(kProtocolVersion);
            request.set_task_id(transfer->metadata.binding.taskId);
            request.set_plugin_instance_id(options.instanceId);
            request.set_expected_node_instance_id(transfer->metadata.binding.nodeInstanceId);
            task::v9::QueryTaskDeliveryResponse response;
            stub.QueryTaskDelivery(&controller, &request, &response, nullptr);
            if (!controller.Failed() && response.protocol_version() == kProtocolVersion) {
                resolved = !response.found() || response.state() == task::v9::RESULT_CONFIRMED ||
                           response.state() == task::v9::DELIVERY_CANCELLED;
                retryReport = response.found() && (response.state() == task::v9::RESULT_RECEIVED ||
                                                   (response.state() == task::v9::AUTHORIZED && acknowledged));
            }
        }
        EndRpc();
        {
            std::lock_guard<std::mutex> lock(mutex);
            // 已完整交付后只重确认元数据；没有 ACK 时不能从失联推导交付成功。
            const auto confirmationDeadline = std::min(transfer->deadline, options.shutdown->Deadline());
            if (resolved || Clock::now() >= confirmationDeadline) {
                if (!resolved) {
                    WARNLOG(
                        "任务结果确认期限已到，仅释放本地通信记录，不推导交付或执行退出：%s",
                        transfer->metadata.binding.taskId.c_str()
                    );
                }
                transfer->delivery = Delivery::kResolved;
            } else {
                transfer->delivery = retryReport ? Delivery::kReportPending : Delivery::kQueryPending;
                transfer->retryAt = Clock::now() + options.retryBackoff;
            }
            Retire(transfer);
        }
    }
    void Backoff(std::chrono::milliseconds interval = std::chrono::milliseconds::zero())
    {
        if (interval == std::chrono::milliseconds::zero()) {
            interval = options.retryBackoff;
        }
        std::unique_lock<std::mutex> lock(mutex);
        changed.wait_for(lock, interval, [&] {
            if (fetchClosed) {
                return true;
            }
            return std::any_of(transfers.begin(), transfers.end(), [](const auto& entry) {
                const auto& transfer = entry.second;
                return transfer->delivery == Delivery::kReportPending || transfer->delivery == Delivery::kQueryPending;
            });
        });
    }
    void Run() noexcept
    {
        try {
            for (;;) {
                std::shared_ptr<Transfer> confirmation;
                Delivery pending = Delivery::kQueryPending;
                {
                    std::unique_lock<std::mutex> lock(mutex);
                    auto retryAt = Clock::time_point::max();
                    for (const auto& [id, transfer] : transfers) {
                        (void)id;
                        const auto confirmationDeadline = std::min(transfer->deadline, options.shutdown->Deadline());
                        if ((transfer->delivery == Delivery::kReportPending ||
                             transfer->delivery == Delivery::kQueryPending) &&
                            (transfer->retryAt <= Clock::now() || confirmationDeadline <= Clock::now())) {
                            confirmation = transfer;
                            pending = transfer->delivery;
                            break;
                        }
                        if (transfer->delivery == Delivery::kReportPending ||
                            transfer->delivery == Delivery::kQueryPending) {
                            retryAt = std::min({retryAt, transfer->retryAt, confirmationDeadline});
                        }
                    }
                    if (fetchClosed && transfers.empty()) {
                        break;
                    }
                    if (!confirmation && retryAt != Clock::time_point::max()) {
                        changed.wait_until(lock, std::min(retryAt, options.shutdown->Deadline()));
                        continue;
                    }
                    if (!confirmation && (fetchClosed || transfers.size() >= options.maxLiveSessions)) {
                        changed.wait_for(lock, options.retryBackoff);
                        continue;
                    }
                }
                if (confirmation) {
                    Confirm(confirmation, pending);
                } else if (options.registered && !options.registered()) {
                    Backoff();
                } else {
                    Fetch();
                }
            }
        } catch (const std::exception& error) {
            ERRLOG("插件订阅线程退出：%s", error.what());
        } catch (...) {
            ERRLOG("插件订阅线程发生未知异常");
        }
        std::lock_guard<std::mutex> lock(mutex);
        exited = true;
        rpc = Rpc::kNone;
        callId.reset();
        changed.notify_all();
    }

    PluginRuntime& runtime;
    std::shared_ptr<TaskStream> streams;
    PluginTaskSubscriptionOptions options;
    brpc::Channel channel;
    std::string nodeInstanceId;
    // 唯一订阅线程拥有；响应不确定时保留同一 ID，不能重新领取另一个任务。
    std::optional<std::string> pendingFetchId;
    mutable std::mutex mutex;
    std::condition_variable changed;
    std::map<std::string, std::shared_ptr<Transfer>> transfers;
    Rpc rpc = Rpc::kNone;
    std::optional<brpc::CallId> callId;
    bool started = false;
    bool fetchClosed = false;
    bool exited = false;
};

PluginTaskSubscription::PluginTaskSubscription(
    PluginRuntime& runtime, std::shared_ptr<TaskStream> streams, PluginTaskSubscriptionOptions options
)
{
    if (!streams || options.platformEndpoint.empty() || options.pluginEndpoint.empty() ||
        !IsValidUuid(options.instanceId) || options.instanceId != runtime.InstanceId() ||
        options.maxLiveSessions == 0 || !options.shutdown || options.fetchWait.count() <= 0 ||
        options.fetchWait.count() > 30000 || options.retryBackoff.count() <= 0 || options.rpcTimeout.count() <= 0 ||
        options.rpcTimeout.count() > std::numeric_limits<int>::max() - 30000) {
        throw std::invalid_argument("插件订阅需要完整实例、节点端点、有界容量和等待期限");
    }
    m_state = std::make_shared<State>(runtime, std::move(streams), std::move(options));
}
PluginTaskSubscription::~PluginTaskSubscription()
{
    CloseFetch();
    if (m_thread.joinable()) {
        m_thread.join();
    }
}
bool PluginTaskSubscription::Start()
{
    std::lock_guard<std::mutex> lock(m_state->mutex);
    if (m_state->started || m_state->fetchClosed) {
        return false;
    }
    try {
        m_thread = std::thread([state = m_state] { state->Run(); });
        m_state->started = true;
        return true;
    } catch (...) {
        m_state->exited = true;
        return false;
    }
}
void PluginTaskSubscription::CloseFetch()
{
    std::optional<brpc::CallId> cancel;
    {
        std::lock_guard<std::mutex> lock(m_state->mutex);
        m_state->fetchClosed = true;
        if (m_state->rpc == State::Rpc::kFetching || m_state->rpc == State::Rpc::kConnecting) {
            cancel = m_state->callId;
        }
        m_state->changed.notify_all();
    }
    if (cancel) {
        brpc::StartCancel(*cancel);
    }
}
bool PluginTaskSubscription::WaitDrained(std::chrono::milliseconds timeout)
{
    const auto deadline = Clock::now() + timeout;
    std::unique_lock<std::mutex> lock(m_state->mutex);
    const bool clean = m_state->changed.wait_until(lock, deadline, [&] {
        return (!m_state->started || m_state->exited) && m_state->transfers.empty() &&
               m_state->rpc == State::Rpc::kNone;
    });
    lock.unlock();
    if (clean && m_thread.joinable()) {
        m_thread.join();
    }
    return clean;
}
PluginTaskSubscriptionSnapshot PluginTaskSubscription::Snapshot() const
{
    std::lock_guard<std::mutex> lock(m_state->mutex);
    std::size_t pending = 0;
    for (const auto& [id, transfer] : m_state->transfers) {
        (void)id;
        if (transfer->delivery == State::Delivery::kAwaitAcknowledgement ||
            transfer->delivery == State::Delivery::kReportPending ||
            transfer->delivery == State::Delivery::kQueryPending) {
            ++pending;
        }
    }
    return {
        m_state->transfers.size(), pending, m_state->rpc == State::Rpc::kNone ? 0U : 1U,
        m_state->rpc == State::Rpc::kFetching, m_state->fetchClosed
    };
}
}  // namespace dcp::plugin
