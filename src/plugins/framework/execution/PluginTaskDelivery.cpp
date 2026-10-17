#include "PluginTaskDelivery.h"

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
        PluginSelection selection;
        std::string requestId;
        PayloadEncoding outputEncoding = PayloadEncoding::kUnspecified;
        Clock::time_point retryAt = Clock::time_point::min();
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
            transfers.erase(transfer->binding.taskId);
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
    void Confirm(const std::shared_ptr<Transfer>& transfer, Delivery pending)
    {
        bool resolved = false;
        bool retryReport = false;
        bool acknowledged = false;
        bool reportRejected = false;
        ConfirmationCandidate candidate;
        std::optional<TaskReport> result;
        {
            std::lock_guard<std::mutex> lock(mutex);
            acknowledged = transfer->acknowledged;
            candidate = transfer->candidate;
            result = candidate == ConfirmationCandidate::kOriginal ? transfer->result : transfer->fallbackResult;
        }
        brpc::Controller controller;
        controller.set_timeout_ms(Timeout(options.rpcTimeout));
        BeginRpc();
        task::v12::PluginTaskService_Stub stub(&channel);
        if (pending == Delivery::kReportPending) {
            if (!result) {
                throw std::logic_error("结果确认记录缺少已返回的有限元数据");
            }
            task::v12::ReportTaskResultRequest request;

            request.set_task_id(transfer->binding.taskId);
            request.set_plugin_instance_id(options.instanceId);
            request.set_expected_node_instance_id(transfer->binding.nodeInstanceId);
            protocol::v12::WriteTaskReport(
                transfer->requestId, transfer->selection, transfer->outputEncoding, options.instanceId, *result,
                request.mutable_outcome()
            );
            execution::v12::ExecutionControlResponse response;
            stub.ReportTaskResult(&controller, &request, &response, nullptr);
            resolved = !controller.Failed() && response.accepted();
            reportRejected = !controller.Failed() && !response.accepted();
        } else {
            task::v12::QueryTaskDeliveryRequest request;

            request.set_task_id(transfer->binding.taskId);
            request.set_plugin_instance_id(options.instanceId);
            request.set_expected_node_instance_id(transfer->binding.nodeInstanceId);
            task::v12::QueryTaskDeliveryResponse response;
            stub.QueryTaskDelivery(&controller, &request, &response, nullptr);
            if (!controller.Failed()) {
                execution_contract::ExecutionFailure queryFailure;
                std::string queryMessage;
                const auto state = protocol::v12::ReadTaskDeliveryResponse(response, queryFailure, queryMessage);
                if (state) {
                    resolved = *state == task::v12::UNKNOWN || *state == task::v12::RESULT_CONFIRMED ||
                               *state == task::v12::DELIVERY_CANCELLED;
                    retryReport =
                        *state == task::v12::RESULT_RECEIVED || (*state == task::v12::AUTHORIZED && acknowledged);
                } else {
                    WARNLOG(
                        "投递确认查询失败，保留原记录：taskId=%s，code=%d，%s", transfer->binding.taskId.c_str(),
                        static_cast<int>(queryFailure.code), queryMessage.c_str()
                    );
                }
            }
        }
        EndRpc();
        {
            std::lock_guard<std::mutex> lock(mutex);
            // 已完整交付后只重确认元数据；没有 ACK 时不能从失联推导交付成功。
            // 已接管结果的有限元数据确认独立于计算期限；占用有界槽直到确认或宿主停止期限。
            const auto confirmationDeadline = options.shutdown->Deadline();
            if (resolved || Clock::now() >= confirmationDeadline) {
                if (!resolved) {
                    WARNLOG(
                        "任务结果确认期限已到，仅释放本地通信记录，不推导交付或执行退出：%s",
                        transfer->binding.taskId.c_str()
                    );
                }
                transfer->delivery = Delivery::kResolved;
            } else {
                if (reportRejected) {
                    if (candidate == ConfirmationCandidate::kOriginal && transfer->fallbackResult) {
                        transfer->candidate = ConfirmationCandidate::kFallback;
                        retryReport = true;
                    } else {
                        transfer->candidate = ConfirmationCandidate::kOriginal;
                    }
                }
                transfer->delivery = retryReport ? Delivery::kReportPending : Delivery::kQueryPending;
                transfer->retryAt = Clock::now() + options.retryBackoff;
            }
            Retire(transfer);
        }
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
                        if (transfer->delivery != Delivery::kReportPending &&
                            transfer->delivery != Delivery::kQueryPending) {
                            continue;
                        }
                        const auto confirmationDeadline = options.shutdown->Deadline();
                        if (transfer->retryAt <= Clock::now() || confirmationDeadline <= Clock::now()) {
                            confirmation = transfer;
                            pending = transfer->delivery;
                            break;
                        }
                        retryAt = std::min({retryAt, transfer->retryAt, confirmationDeadline});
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
                Confirm(confirmation, pending);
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
    if (!streams || options.platformEndpoint.empty() || !IsValidUuid(options.instanceId) ||
        options.instanceId != runtime.InstanceId() || options.maxLiveSessions == 0 || !options.shutdown ||
        options.retryBackoff.count() <= 0 || options.rpcTimeout.count() <= 0 ||
        options.rpcTimeout.count() > std::numeric_limits<int>::max()) {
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
    brpc::Controller& controller, const task::v12::TaskAssignment& request, task::v12::BoundTaskResponse& response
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
        protocol::v12::WriteExecutionError(
            std::get<execution_contract::ExecutionFailure>(failure.value), failure.message, response.mutable_error()
        );
    };
    std::string error;
    const auto& definition = state->runtime.Advertisement().definition;
    auto metadata = protocol::v12::ReadAssignment(request, error);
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
    const auto inputSize = TaskStream::ReadInputSize(controller, definition.limits.maxInputSize, error);
    if (!inputSize) {
        reject(
            TaskOutcome::Failed(ExecutionCode::kInvalidArgument, "任务输入头非法：" + error, ExecutionFact::kNotStarted)
        );
        return;
    }
    auto transfer = std::make_shared<State::Transfer>();
    transfer->binding = metadata->binding;
    transfer->selection = metadata->selection;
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
        // Runtime 已核对发布和操作，编码直接取该不可变操作定义，不再重复执行接纳校验。
        const auto* operation = FindPluginOperation(definition.operations, metadata->selection.operation);
        const auto* capability =
            state->runtime.Advertisement().capabilities.FindOperation(metadata->selection.operation);
        transfer->outputEncoding = operation->outputEncoding;
        const auto remaining =
            std::chrono::duration_cast<std::chrono::milliseconds>(task->Deadline() - Clock::now()).count();
        if (remaining <= 0) {
            state->Closed(transfer);
            reject(TaskOutcome::Failed(ExecutionCode::kTimeout, "插件接纳任务时期限已到", ExecutionFact::kNotStarted));
            return;
        }
        TaskStreamContract contract;
        contract.request.requestId = metadata->requestId;
        contract.selection = metadata->selection;
        contract.inputEncoding = operation->inputEncoding;
        contract.outputEncoding = operation->outputEncoding;
        contract.pluginInstanceId = state->options.instanceId;
        contract.request.inputSize = *inputSize;
        contract.request.maxInputSize = capability->maxInputSize;
        contract.request.maxResultSize = capability->maxResultSize;
        contract.request.deadline = task->Deadline();
        TaskStreamExecutorCallbacks callbacks;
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
    for (const auto& [id, transfer] : m_state->transfers) {
        (void)id;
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
