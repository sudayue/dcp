#include "PluginTaskDelivery.h"

#include <algorithm>
#include <condition_variable>
#include <limits>
#include <map>
#include <mutex>
#include <optional>
#include <ranges>
#include <stdexcept>
#include <utility>

#include <brpc/channel.h>
#include <brpc/controller.h>

#include "infra/log/Log.h"
#include "plugins/framework/execution/PluginRuntime.h"
#include "plugins/framework/execution/PluginShutdown.h"
#include "task_execution.pb.h"
#include "transport/ExecutionCodec.h"
#include "transport/TaskStream.h"

namespace dcp::plugin {
namespace {
using Clock = std::chrono::steady_clock;

}  // namespace

struct PluginTaskDelivery::State final : std::enable_shared_from_this<State>
{
    enum class Delivery
    {
        kReceiving,
        kAwaitAcknowledgement,
        kReportPending,
        kQueryPending,
        kResolved
    };
    enum class ConfirmationCandidate
    {
        kOriginal,
        kFallback
    };
    struct Transfer
    {
        execution_contract::ExecutionBinding binding;
        std::string requestId;
        Clock::time_point retryAt = Clock::now();
        Delivery delivery = Delivery::kReceiving;
        // 通信关闭独立于业务返回和结果确认；真实算法退出由 Runtime/Tracker 维护。
        bool closed = false;
        bool acknowledged = false;
        // 合法组合只有无报告、原报告、原报告及一次 Fail 的备选报告；备选必须伴随原报告。
        // ACK 不带报告内容，候选仅在节点明确拒绝后切换；响应不确定时查询原任务。
        std::optional<TaskReport> result;
        std::optional<TaskReport> fallbackResult;
        ConfirmationCandidate candidate = ConfirmationCandidate::kOriginal;
    };

    State(PluginRuntime& runtime, std::shared_ptr<TaskStream> streams, PluginTaskDeliveryOptions options)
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
            throw std::invalid_argument("插件结果确认节点通道初始化失败");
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
    void BeginRpc()
    {
        std::lock_guard<std::mutex> lock(mutex);
        rpcRunning = true;
    }
    void EndRpc()
    {
        std::lock_guard<std::mutex> lock(mutex);
        rpcRunning = false;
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
            // 迟到的关闭或确认只能退役本次交付，不能删除同一任务 ID 的新登记。
            const auto found = transfers.find(transfer->binding.taskId);
            if (found != transfers.end() && found->second == transfer) {
                transfers.erase(found);
                changed.notify_all();
            }
        }
    }
    void Returned(const std::shared_ptr<Transfer>& transfer, TaskReport report)
    {
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (transfer->delivery == Delivery::kResolved || transfer->acknowledged) {
                return;
            }
            if (!transfer->result) {
                transfer->result = std::move(report);
            } else if (!transfer->fallbackResult) {
                // resultReady 早于实际发送，原结果可能已经接管，也可能被一次传输失败替代。
                // 两份有限元数据均保留，由节点严格确认真实接管的报告，不重发正文或执行。
                transfer->fallbackResult = std::move(report);
            }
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
            // 建流失败可能先内联通知关闭，再由接纳方回滚同一记录。
            if (std::exchange(transfer->closed, true)) {
                return;
            }
            if (transfer->delivery == Delivery::kReceiving) {
                transfer->delivery = Delivery::kResolved;
            } else if (transfer->delivery == Delivery::kAwaitAcknowledgement) {
                transfer->delivery = Delivery::kQueryPending;
            }
            Retire(transfer);
        }
        Wake();
    }
    class RpcGuard
    {
    public:
        explicit RpcGuard(State& owner)
            : m_owner(owner)
        {
            m_owner.BeginRpc();
        }
        ~RpcGuard() { m_owner.EndRpc(); }
        RpcGuard(const RpcGuard&) = delete;
        RpcGuard& operator=(const RpcGuard&) = delete;

    private:
        State& m_owner;
    };
    struct ConfirmOutcome
    {
        bool resolved = false;
        bool retryReport = false;
        bool reportRejected = false;
    };
    ConfirmOutcome SendReport(
        const Transfer& transfer, const std::optional<TaskReport>& report, brpc::Controller& controller
    )
    {
        if (!report) {
            throw std::logic_error("结果确认记录缺少已返回的有限元数据");
        }
        dcp::task::PluginTaskService_Stub stub(&channel);
        dcp::task::ReportTaskResultRequest request;
        request.set_task_id(transfer.binding.taskId);
        request.set_plugin_instance_id(options.instanceId);
        request.set_expected_node_instance_id(transfer.binding.nodeInstanceId);
        // 原报告来自流发送前的精确合同检查；恢复只重发该快照，备用报告只含传输失败。
        protocol::WriteTaskReport(transfer.requestId, *report, request.mutable_outcome());
        dcp::execution::ExecutionControlResponse response;
        stub.ReportTaskResult(&controller, &request, &response, nullptr);
        return {
            .resolved = !controller.Failed() && response.accepted(),
            .retryReport = false,
            .reportRejected = !controller.Failed() && !response.accepted(),
        };
    }
    ConfirmOutcome QueryDelivery(const Transfer& transfer, bool acknowledged, brpc::Controller& controller)
    {
        dcp::task::PluginTaskService_Stub stub(&channel);
        dcp::task::QueryTaskDeliveryRequest request;
        request.set_task_id(transfer.binding.taskId);
        request.set_plugin_instance_id(options.instanceId);
        request.set_expected_node_instance_id(transfer.binding.nodeInstanceId);
        dcp::task::QueryTaskDeliveryResponse response;
        stub.QueryTaskDelivery(&controller, &request, &response, nullptr);
        if (controller.Failed()) {
            return {};
        }
        const auto decoded = protocol::ReadTaskDeliveryResponse(response);
        if (const auto* state = std::get_if<dcp::task::TaskDeliveryState>(&decoded)) {
            return {
                .resolved = *state == dcp::task::UNKNOWN || *state == dcp::task::RESULT_CONFIRMED ||
                            *state == dcp::task::DELIVERY_CANCELLED,
                .retryReport =
                    *state == dcp::task::RESULT_RECEIVED || (*state == dcp::task::AUTHORIZED && acknowledged),
                .reportRejected = false,
            };
        }
        const auto& failure = std::get<TaskReport>(decoded);
        WARNLOG(
            "投递确认查询失败，保留原记录：taskId=%s，code=%d，%s", transfer.binding.taskId.c_str(),
            static_cast<int>(failure.Code()), failure.message.c_str()
        );
        return {};
    }
    void Confirm(const std::shared_ptr<Transfer>& transfer, Delivery pending)
    {
        bool acknowledged = false;
        ConfirmationCandidate candidate;
        std::optional<TaskReport> report;
        {
            std::lock_guard<std::mutex> lock(mutex);
            acknowledged = transfer->acknowledged;
            candidate = transfer->candidate;
            report = candidate == ConfirmationCandidate::kOriginal ? transfer->result : transfer->fallbackResult;
        }
        ConfirmOutcome outcome;
        {
            brpc::Controller controller;
            controller.set_timeout_ms(Timeout(options.rpcTimeout));
            const RpcGuard rpcGuard(*this);
            outcome = pending == Delivery::kReportPending ? SendReport(*transfer, report, controller)
                                                          : QueryDelivery(*transfer, acknowledged, controller);
        }
        {
            std::lock_guard<std::mutex> lock(mutex);
            // 已完整交付后只重确认元数据；没有 ACK 时不能从失联推导交付成功。
            // 已接管结果的有限元数据确认独立于计算期限；占用有界槽直到确认或宿主停止期限。
            const auto confirmationDeadline = options.shutdown->Deadline();
            if (outcome.resolved || Clock::now() >= confirmationDeadline) {
                if (!outcome.resolved) {
                    WARNLOG(
                        "任务结果确认期限已到，仅释放本地通信记录，不推导交付或执行退出：%s",
                        transfer->binding.taskId.c_str()
                    );
                }
                transfer->delivery = Delivery::kResolved;
            } else {
                if (outcome.reportRejected) {
                    if (candidate == ConfirmationCandidate::kOriginal && transfer->fallbackResult) {
                        transfer->candidate = ConfirmationCandidate::kFallback;
                        outcome.retryReport = true;
                    } else {
                        transfer->candidate = ConfirmationCandidate::kOriginal;
                    }
                }
                transfer->delivery = outcome.retryReport ? Delivery::kReportPending : Delivery::kQueryPending;
                transfer->retryAt = Clock::now() + options.retryBackoff;
            }
            Retire(transfer);
        }
    }
    void DeferAfterConfirmException(const std::shared_ptr<Transfer>& transfer) noexcept
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (Clock::now() >= options.shutdown->Deadline()) {
            transfer->delivery = Delivery::kResolved;
        } else {
            transfer->retryAt = Clock::now() + options.retryBackoff;
        }
        Retire(transfer);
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
                    const auto now = Clock::now();
                    const auto confirmationDeadline = options.shutdown->Deadline();
                    for (const auto& transfer : transfers | std::views::values) {
                        if (transfer->delivery != Delivery::kReportPending &&
                            transfer->delivery != Delivery::kQueryPending) {
                            continue;
                        }
                        const auto due = std::min(transfer->retryAt, confirmationDeadline);
                        if (due < retryAt) {
                            retryAt = due;
                            confirmation = transfer;
                            pending = transfer->delivery;
                        }
                    }
                    // 最早到期者先处理；慢失败更新自己的 retryAt 后，不能按 taskId 抢回后续记录的机会。
                    if (retryAt > now) {
                        confirmation.reset();
                    }
                    if (admissionClosed && transfers.empty()) {
                        break;
                    }
                    if (!confirmation) {
                        if (retryAt == Clock::time_point::max()) {
                            changed.wait(lock);
                        } else {
                            changed.wait_until(lock, retryAt);
                        }
                        continue;
                    }
                }
                try {
                    Confirm(confirmation, pending);
                } catch (const std::exception& error) {
                    ERRLOG(
                        "单次结果确认异常，延后重试并保持确认线程运行：taskId=%s，%s",
                        confirmation->binding.taskId.c_str(), error.what()
                    );
                    DeferAfterConfirmException(confirmation);
                } catch (...) {
                    ERRLOG(
                        "单次结果确认发生未知异常，延后重试并保持确认线程运行：taskId=%s",
                        confirmation->binding.taskId.c_str()
                    );
                    DeferAfterConfirmException(confirmation);
                }
            }
        } catch (const std::exception& error) {
            ERRLOG("插件结果确认线程退出：%s", error.what());
        } catch (...) {
            ERRLOG("插件结果确认线程发生未知异常");
        }
        std::lock_guard<std::mutex> lock(mutex);
        exited = true;
        rpcRunning = false;
        changed.notify_all();
    }

    PluginRuntime& runtime;
    std::shared_ptr<TaskStream> streams;
    PluginTaskDeliveryOptions options;
    brpc::Channel channel;
    mutable std::mutex mutex;
    std::condition_variable changed;
    std::map<std::string, std::shared_ptr<Transfer>> transfers;
    std::size_t admissions = 0;
    bool rpcRunning = false;
    bool started = false;
    bool admissionClosed = false;
    bool exited = false;
};

PluginTaskDelivery::PluginTaskDelivery(
    PluginRuntime& runtime, std::shared_ptr<TaskStream> streams, PluginTaskDeliveryOptions options
)
{
    if (!streams || options.platformEndpoint.empty() || options.instanceId != runtime.InstanceId() ||
        options.maxLiveSessions == 0 || !options.shutdown || options.retryBackoff.count() <= 0 ||
        options.rpcTimeout.count() <= 0 || options.rpcTimeout.count() > std::numeric_limits<int>::max()) {
        throw std::invalid_argument("插件任务交付需要准确实例、节点端点、有界容量和确认期限");
    }
    m_state = std::make_shared<State>(runtime, std::move(streams), std::move(options));
}
PluginTaskDelivery::~PluginTaskDelivery()
{
    CloseAdmission();
    if (m_thread.joinable()) {
        m_thread.join();
    }
}
bool PluginTaskDelivery::Start()
{
    std::lock_guard<std::mutex> lock(m_state->mutex);
    if (m_state->started || m_state->admissionClosed) {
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
void PluginTaskDelivery::ExecuteTask(
    brpc::Controller& controller, const dcp::task::TaskAssignment& request, dcp::task::BoundTaskResponse& response
)
{
    using execution_contract::ExecutionCode;
    using execution_contract::ExecutionFact;
    const auto state = m_state;
    struct AdmissionTail
    {
        explicit AdmissionTail(std::shared_ptr<State> state)
            : state(std::move(state))
        {
            std::lock_guard<std::mutex> lock(this->state->mutex);
            ++this->state->admissions;
        }
        ~AdmissionTail()
        {
            std::lock_guard<std::mutex> lock(state->mutex);
            --state->admissions;
            state->changed.notify_all();
        }
        std::shared_ptr<State> state;
    } admissionTail{state};
    response.Clear();
    const auto receivedAt = Clock::now();
    const auto reject = [&](TaskOutcome failure) {
        if (controller.has_remote_stream()) {
            const auto rejectLifetime = std::max<std::uint64_t>(
                1, std::min<std::uint64_t>(
                       request.remaining_timeout(), static_cast<std::uint64_t>(state->options.rpcTimeout.count())
                   )
            );
            if (!state->streams->AcceptRejected(controller, receivedAt + std::chrono::milliseconds(rejectLifetime))) {
                controller.SetFailed("插件拒绝任务流的容量已满");
                return;
            }
        }
        protocol::WriteExecutionError(
            std::get<execution_contract::ExecutionFailure>(failure.value), failure.message, response.mutable_error()
        );
    };
    std::string error;
    const auto& execution = state->runtime.Configuration().execution;
    auto metadata = protocol::ReadAssignment(request, error);
    if (!metadata) {
        reject(TaskOutcome::Failed(
            ExecutionCode::kInvalidArgument, "直接交付任务合同非法：" + error, ExecutionFact::kNotStarted
        ));
        return;
    }
    if (!controller.has_remote_stream()) {
        reject(TaskOutcome::Failed(ExecutionCode::kInvalidArgument, "任务交付缺少正文流", ExecutionFact::kNotStarted));
        return;
    }
    std::size_t maxInputBytes = 0;
    for (const auto& enabled : execution.author.operations) {
        maxInputBytes = std::max(maxInputBytes, enabled.maxInputBytes);
    }
    const auto inputSize = TaskStream::ReadInputSize(controller, maxInputBytes, error);
    if (!inputSize) {
        reject(
            TaskOutcome::Failed(ExecutionCode::kInvalidArgument, "任务输入头非法：" + error, ExecutionFact::kNotStarted)
        );
        return;
    }
    auto transfer = std::make_shared<State::Transfer>();
    transfer->binding = metadata->binding;
    transfer->requestId = metadata->requestId;
    std::optional<TaskOutcome> admissionFailure;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        if (!state->started || state->admissionClosed || state->exited ||
            state->options.shutdown->Deadline() != Clock::time_point::max()) {
            admissionFailure =
                TaskOutcome::Failed(ExecutionCode::kStopping, "插件已关闭新任务接纳", ExecutionFact::kNotStarted);
        } else if (state->transfers.size() >= state->options.maxLiveSessions) {
            admissionFailure =
                TaskOutcome::Failed(ExecutionCode::kUnavailable, "插件任务交付容量已满", ExecutionFact::kNotStarted);
        } else if (!state->transfers.emplace(transfer->binding.taskId, transfer).second) {
            admissionFailure = TaskOutcome::Failed(
                ExecutionCode::kNotDispatched, "任务已接纳，不允许重复交付", ExecutionFact::kNotStarted
            );
        }
    }
    if (admissionFailure) {
        reject(std::move(*admissionFailure));
        return;
    }
    try {
        const auto deadline = receivedAt + std::chrono::milliseconds(request.remaining_timeout());
        auto prepared = state->runtime.PrepareTask(*metadata, *inputSize, deadline);
        if (auto* failure = std::get_if<TaskOutcome>(&prepared)) {
            state->Closed(transfer);
            reject(std::move(*failure));
            return;
        }
        auto task = std::get<std::shared_ptr<PluginRuntime::Task>>(std::move(prepared));
        const auto remaining =
            std::chrono::duration_cast<std::chrono::milliseconds>(task->Deadline() - Clock::now()).count();
        if (remaining <= 0) {
            state->Closed(transfer);
            reject(TaskOutcome::Failed(ExecutionCode::kTimeout, "插件接纳任务时期限已到", ExecutionFact::kNotStarted));
            return;
        }
        auto contract = task->Contract();
        TaskStreamExecutorCallbacks callbacks;
        callbacks.receiveInput = task->InputReceiver();
        callbacks.resultConfirmed = [state, transfer] { state->Acknowledged(transfer); };
        callbacks.resultReady = [state, transfer](TaskReport report) { state->Returned(transfer, std::move(report)); };
        callbacks.closed = [state, transfer] { state->Closed(transfer); };
        callbacks.execute = [task](TaskRequest input, TaskDone done) {
            task->Execute(std::move(input.input), std::move(done));
        };
        TaskReport rejection;
        auto session = state->streams->Accept(controller, std::move(contract), std::move(callbacks), &rejection);
        if (!session) {
            state->Closed(transfer);
            reject(
                {std::get<execution_contract::ExecutionFailure>(std::move(rejection.value)),
                 std::move(rejection.message)}
            );
            return;
        }
        response.set_remaining_timeout(static_cast<std::uint64_t>(remaining));
    } catch (const std::exception& failure) {
        state->Closed(transfer);
        reject(TaskOutcome::Failed(
            ExecutionCode::kInternal, "插件任务接纳失败：" + std::string(failure.what()), ExecutionFact::kNotStarted
        ));
    } catch (...) {
        state->Closed(transfer);
        reject(TaskOutcome::Failed(ExecutionCode::kInternal, "插件任务接纳发生未知异常", ExecutionFact::kNotStarted));
    }
}
void PluginTaskDelivery::CloseAdmission()
{
    std::lock_guard<std::mutex> lock(m_state->mutex);
    m_state->admissionClosed = true;
    m_state->changed.notify_all();
}
bool PluginTaskDelivery::WaitDrained(std::chrono::milliseconds timeout)
{
    const auto deadline = Clock::now() + timeout;
    std::unique_lock<std::mutex> lock(m_state->mutex);
    const bool clean = m_state->changed.wait_until(lock, deadline, [&] {
        return (!m_state->started || m_state->exited) && m_state->transfers.empty() && m_state->admissions == 0 &&
               !m_state->rpcRunning;
    });
    lock.unlock();
    if (clean && m_thread.joinable()) {
        m_thread.join();
    }
    return clean;
}
PluginTaskDeliverySnapshot PluginTaskDelivery::Snapshot() const
{
    std::lock_guard<std::mutex> lock(m_state->mutex);
    std::size_t pending = 0;
    for (const auto& transfer : m_state->transfers | std::views::values) {
        if (transfer->delivery == State::Delivery::kAwaitAcknowledgement ||
            transfer->delivery == State::Delivery::kReportPending ||
            transfer->delivery == State::Delivery::kQueryPending) {
            ++pending;
        }
    }
    return {
        m_state->transfers.size(), pending, m_state->admissions + (m_state->rpcRunning ? 1U : 0U),
        m_state->admissionClosed
    };
}
}  // namespace dcp::plugin
