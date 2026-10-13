/** @file NodeExecutionService.cpp
 * @brief Worker 异步计算与请求生命周期准入
 */
#include "NodeExecutionService.h"

#include <array>
#include <chrono>
#include <ctime>
#include <deque>
#include <exception>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include <bthread/condition_variable.h>
#include <bthread/mutex.h>
#include <nlohmann/json.hpp>

#include "ExecutionAdmission.h"
#include "ExecutionTypes.h"
#include "infra/log/Log.h"

namespace dcp {
using execution_contract::ExecutionCode;
using execution_contract::ExecutionOutcome;

namespace {
timespec WallDeadline(node_execution::TimePoint deadline)
{
    const auto remaining =
        std::max(deadline - node_execution::TimePoint::clock::now(), node_execution::TimePoint::duration::zero());
    const auto due = std::chrono::system_clock::now() + remaining;
    const auto seconds = std::chrono::time_point_cast<std::chrono::seconds>(due);
    return {
        static_cast<time_t>(seconds.time_since_epoch().count()),
        static_cast<long>(std::chrono::duration_cast<std::chrono::nanoseconds>(due - seconds).count())
    };
}

bool SameReport(const TaskReport& left, const TaskReport& right)
{
    if (left.value.index() != right.value.index() || left.message != right.message) {
        return false;
    }
    if (const auto* delivered = std::get_if<TaskDelivered>(&left.value)) {
        const auto& repeated = std::get<TaskDelivered>(right.value);
        return delivered->encoding == repeated.encoding && delivered->size == repeated.size &&
               delivered->receipt.target == repeated.receipt.target &&
               delivered->receipt.operation == repeated.receipt.operation &&
               delivered->receipt.pluginInstanceId == repeated.receipt.pluginInstanceId;
    }
    const auto& failure = std::get<execution_contract::ExecutionFailure>(left.value);
    const auto& repeated = std::get<execution_contract::ExecutionFailure>(right.value);
    return failure.code == repeated.code && failure.fact == repeated.fact &&
           failure.diagnostics == repeated.diagnostics && failure.externalCode == repeated.externalCode;
}
}  // namespace

struct NodeExecutionService::Impl : std::enable_shared_from_this<Impl>
{
    class Permit
    {
    public:
        explicit Permit(std::shared_ptr<Impl> service)
            : m_service(std::move(service))
        {
        }
        Permit(Permit&& other) noexcept
            : m_service(std::move(other.m_service))
        {
        }
        Permit& operator=(Permit&&) = delete;
        Permit(const Permit&) = delete;
        Permit& operator=(const Permit&) = delete;
        ~Permit()
        {
            if (m_service) {
                std::lock_guard<bthread::Mutex> lock(m_service->mutex);
                m_service->admission.Release();
                m_service->condition.notify_all();
            }
        }

    private:
        std::shared_ptr<Impl> m_service;
    };

    struct Call
    {
        Call(Permit admitted, TaskReportDone completion)
            : permit(std::move(admitted))
            , done(std::move(completion))
        {
        }
        ~Call()
        {
            if (!executionSent && done) {
                CompleteReport(
                    {execution_contract::ExecutionFailure{
                         ExecutionCode::kNotDispatched, {}, std::nullopt, execution_contract::ExecutionFact::kNotStarted
                     },
                     "中转准备后未派发"}
                );
            }
            done = {};
            reservation.reset();
            if (taskId) {
                owner->DrainTransport(*taskId);
            }
        }
        void Reject(ExecutionOutcome failure)
        {
            if (!failure.ExecutionMayContinue()) {
                failure.ConfirmNotStarted();
            }
            CompleteReport(
                {std::get<execution_contract::ExecutionFailure>(std::move(failure.value)), std::move(failure.message)}
            );
        }
        void CompleteReport(TaskReport report)
        {
            TaskReportDone completion;
            std::function<void()> cancelDelivery;
            {
                std::lock_guard<std::mutex> lock(completionMutex);
                completion = std::exchange(done, {});
            }
            if (!completion) {
                return;
            }
            if (taskId) {
                std::lock_guard<bthread::Mutex> lock(owner->mutex);
                const auto found = owner->tasks.find(*taskId);
                if (found != owner->tasks.end()) {
                    if (!found->second.ExecutionClaimed() && !report.IsSucceeded()) {
                        // 本机账本证明从未授予执行权，流失联也不能保留可能运行的事实。
                        std::get<execution_contract::ExecutionFailure>(report.value).fact =
                            execution_contract::ExecutionFact::kNotStarted;
                        cancelDelivery = found->second.TakeDeliveryCancel();
                    }
                    found->second.Complete(report.Code(), report.WasNotStarted());
                    if (!found->second.DeliveredReport()) {
                        found->second.CancelDelivery();
                    }
                    owner->condition.notify_all();
                }
            }
            if (cancelDelivery) {
                try {
                    cancelDelivery();
                } catch (...) {
                    WARNLOG("未授权任务交付结束时取消捕获异常，保留真实尾部");
                }
            }
            try {
                completion(std::move(report));
            } catch (...) {
                ERRLOG("NodeExecutionService 中转交付事实通知异常");
            }
        }
        bool Begin()
        {
            std::lock_guard<std::mutex> lock(completionMutex);
            if (executionSent || !done) {
                return false;
            }
            executionSent = true;
            return true;
        }
        // 先清理上游捕获，再归还插件预留，最后归还 Permit；局部发起者也持有 Call，覆盖内联完成后的发起尾部。
        Permit permit;
        std::shared_ptr<Impl> owner;
        std::optional<std::string> taskId;
        std::shared_ptr<PluginReservation> reservation;
        TaskReportDone done;
        execution_contract::ExecutionAuthorization metadata;
        node_execution::TimePoint deadline;
        std::mutex completionMutex;
        bool executionSent = false;
    };

    Impl(NodeExecutionOptions options, PluginService& service)
        : plugins(service)
        , admission(options.maxTasks)
        , limits(options)
    {
        retiredPluginReports.reserve(limits.maxTaskRecords);
    }

    std::optional<Permit> TryAcquire()
    {
        std::lock_guard<bthread::Mutex> lock(mutex);
        if (!admission.TryAcquire()) {
            return std::nullopt;
        }
        return std::optional<Permit>(std::in_place, shared_from_this());
    }

    static void DeliverFailure(TaskReportDone& done, ExecutionOutcome outcome)
    {
        if (done) {
            done({std::get<execution_contract::ExecutionFailure>(std::move(outcome.value)), std::move(outcome.message)}
            );
        }
    }
    std::shared_ptr<Call> PrepareExecution(
        execution_contract::ExecutionAuthorization metadata, node_execution::TimePoint deadline, TaskReportDone done
    )
    {
        if (!done) {
            throw std::invalid_argument("计算完成函数不得为空");
        }
        auto permit = TryAcquire();
        if (!permit) {
            DeliverFailure(
                done, ExecutionOutcome::Rejected(ExecutionCode::kUnavailable, "Worker 未就绪或并发容量已满")
            );
            return {};
        }
        std::shared_ptr<Call> call;
        try {
            call = std::make_shared<Call>(std::move(*permit), std::move(done));
            call->owner = shared_from_this();
            if (node_execution::TimePoint::clock::now() >= deadline) {
                call->Reject(ExecutionOutcome::Failed(ExecutionCode::kTimeout, "请求期限已到，尚未向插件发送"));
                return {};
            }
            const auto selection = metadata.selection;
            auto reservation = plugins.ReserveTarget(
                selection, metadata.inputSize, metadata.maxResultSize, metadata.binding.pluginInstanceId
            );
            if (!reservation) {
                call->Reject(ExecutionOutcome::Failed(ExecutionCode::kNotFound, "没有符合精确发布、合同和容量的插件"));
                return {};
            }
            call->reservation = std::make_shared<PluginReservation>(std::move(*reservation));
            const auto& reserved = *call->reservation;
            const auto* operation =
                FindPluginOperation(reserved.Target().descriptor.operations, metadata.selection.operation);
            if (!operation || metadata.inputEncoding != operation->inputEncoding) {
                call->Reject(ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "执行操作或调用封装非法"));
                return {};
            }
            if (metadata.binding.taskId.empty() && (operation->kind == PluginOperationKind::kWorkflow ||
                                                    operation->visibility == PluginOperationVisibility::kInternal)) {
                call->Reject(
                    ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "Workflow 或内部操作必须由控制节点授权")
                );
                return {};
            }
            if (!metadata.binding.taskId.empty()) {
                const auto& taskId = metadata.binding.taskId;
                if (metadata.binding.nodeInstanceId != nodeInstanceId ||
                    metadata.binding.pluginInstanceId != reserved.Target().instanceId || !controlInstanceId ||
                    metadata.binding.controlInstanceId != controlInstanceId()) {
                    call->Reject(ExecutionOutcome::Failed(
                        ExecutionCode::kInstanceMismatch, "执行 taskId 与当前节点、插件或操作不符"
                    ));
                    return {};
                }
                if (!authorize) {
                    call->Reject(ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "节点未装配控制执行授权"));
                    return {};
                }
                const auto authorizationStarted = node_execution::TimePoint::clock::now();
                auto authorization = metadata;
                if (auto failure = authorize(authorization)) {
                    call->Reject(std::move(*failure));
                    return {};
                }
                deadline = std::min(
                    deadline, authorizationStarted + std::chrono::milliseconds(authorization.remainingTimeout)
                );
                // 控制确认是阻塞边界，随后再次核对当前代次和真实插件 token。
                if (metadata.binding.controlInstanceId != controlInstanceId() ||
                    !plugins.IsCurrent({reserved.Target().rpcEndpoint, reserved.Target().instanceId})) {
                    call->Reject(
                        ExecutionOutcome::Failed(ExecutionCode::kInstanceMismatch, "确认期间控制或插件代次已更换")
                    );
                    return {};
                }
                bool registered;
                {
                    std::lock_guard<bthread::Mutex> lock(mutex);
                    const bool compute = operation->kind == PluginOperationKind::kCompute;
                    registered = admission.State() == NodeExecutionState::kRunning &&
                                 tasks.size() < limits.maxTaskRecords &&
                                 (!compute || computeInvocations < limits.maxComputeTasks) &&
                                 tasks
                                     .emplace(
                                         taskId,
                                         LocalTask{
                                             taskId,
                                             metadata.binding.controlInstanceId,
                                             metadata.binding.rootTaskId,
                                             operation->kind,
                                             {reserved.Target().rpcEndpoint, reserved.Target().instanceId},
                                             deadline,
                                             metadata.selection,
                                             metadata.requestId,
                                             metadata.inputSize,
                                             metadata.maxResultSize,
                                             metadata.inputEncoding,
                                             operation->outputEncoding,
                                             metadata.requesterInstanceId
                                         }
                                     )
                                     .second;
                    if (registered) {
                        call->taskId = taskId;
                        auto& record = tasks.at(taskId);
                        record.RetainReservation(call->reservation, compute);
                        if (compute) {
                            ++computeInvocations;
                        }
                    }
                }
                if (!registered) {
                    call->Reject(ExecutionOutcome::Failed(ExecutionCode::kUnavailable, "执行 taskId 重复或节点已关闭"));
                    return {};
                }
            }
            metadata.remainingTimeout = static_cast<std::uint64_t>(std::max<std::int64_t>(
                1, std::chrono::duration_cast<std::chrono::milliseconds>(
                       deadline - node_execution::TimePoint::clock::now()
                   )
                       .count()
            ));
            call->metadata = std::move(metadata);
            call->deadline = deadline;
            return call;
        } catch (const std::exception& error) {
            auto outcome =
                ExecutionOutcome::Failed(ExecutionCode::kInternal, "无法发起插件执行：" + std::string(error.what()));
            if (call) {
                call->Reject(std::move(outcome));
            } else {
                DeliverFailure(done, std::move(outcome));
            }
        }
        return {};
    }

    void Close()
    {
        std::vector<std::string> cancelling;
        {
            std::lock_guard<bthread::Mutex> lock(mutex);
            admission.BeginStop();
            for (const auto& [id, record] : tasks) {
                if (!record.IsDrained()) {
                    cancelling.push_back(id);
                }
            }
            condition.notify_all();
        }
        for (const auto& id : cancelling) {
            CancelTask(id, ExecutionCode::kStopping);
        }
    }

    bool Stop(node_execution::TimePoint deadline)
    {
        std::lock_guard<std::mutex> stopLock(stopMutex);
        if (!stopDeadline) {
            stopDeadline = deadline;
        }
        deadline = std::min(deadline, *stopDeadline);
        Close();
        std::unique_lock<bthread::Mutex> lock(mutex);
        const auto isClean = [this] {
            // 已确认任务也可能有较早查询仍借用端口，Join 前必须等工作线程的真实尾部。
            return admission.IsDrained() && waitingPlugins.empty() && observingPlugins.empty() &&
                   (!report || tasks.empty()) &&
                   std::all_of(tasks.begin(), tasks.end(), [](const auto& entry) { return entry.second.IsDrained(); });
        };
        while (!isClean()) {
            if (node_execution::TimePoint::clock::now() >= deadline) {
                if (!stopFailureLogged) {
                    for (const auto& [id, record] : tasks) {
                        static_cast<void>(id);
                        record.LogPending();
                    }
                    stopFailureLogged = true;
                }
                return false;
            }
            condition.wait_until(lock, WallDeadline(deadline));
        }
        monitorStopped = true;
        condition.notify_all();
        lock.unlock();
        JoinObservers();
        lock.lock();
        observations.clear();
        observingPlugins.clear();
        admission.FinishStop();
        return true;
    }

    PluginService& plugins;
    struct ExecutionObservation
    {
        std::string taskId;
        node_execution::RuntimeToken token;
        execution_contract::ExecutionPhase phase;
        std::optional<ExecutionCode> stopReason;
        node_execution::TimePoint deadline;
        bool executionClaimed;
    };
    struct LocalTask
    {
        LocalTask() = default;
        LocalTask(
            std::string id, std::string control, std::string root, PluginOperationKind operationKind,
            node_execution::RuntimeToken plugin, node_execution::TimePoint expiry, PluginSelection selected,
            std::string request, std::size_t bytes, std::size_t resultSize, PayloadEncoding input,
            PayloadEncoding output, std::string requester
        )
            : taskId(std::move(id))
            , controlInstanceId(std::move(control))
            , rootTaskId(std::move(root))
            , kind(operationKind)
            , token(std::move(plugin))
            , deadline(expiry)
            , selection(std::move(selected))
            , requestId(std::move(request))
            , inputSize(bytes)
            , maxResultSize(resultSize)
            , inputEncoding(input)
            , outputEncoding(output)
            , requesterInstanceId(std::move(requester))
        {
        }
        void RetainReservation(std::shared_ptr<PluginReservation> reservation, bool compute)
        {
            m_reservation = std::move(reservation);
            m_computeCredit = compute;
        }
        void Complete(ExecutionCode code, bool wasNotStarted)
        {
            m_logicalClosed = true;
            if (!m_terminalCode) {
                m_terminalCode = code;
            }
            if (wasNotStarted) {
                m_phase = execution_contract::ExecutionPhase::kDrained;
                if (!m_executionClaimed) {
                    m_delivery = TaskDeliveryState::kCancelled;
                }
            }
        }
        void RequestCancel(ExecutionCode reason)
        {
            m_logicalClosed = true;
            CancelDelivery();
            if (m_phase != execution_contract::ExecutionPhase::kDrained && !m_stopReason) {
                m_stopReason = reason;
            }
        }
        void CancelDelivery()
        {
            // 完整接管是可信交付事实，迟到取消和停止不能抹去尚待元数据确认的记录。
            if (m_delivery != TaskDeliveryState::kReported && m_delivery != TaskDeliveryState::kResultReceived) {
                m_delivery = TaskDeliveryState::kCancelled;
            }
        }
        bool ClaimExecution()
        {
            if (m_executionClaimed || m_logicalClosed || m_stopReason || m_delivery != TaskDeliveryState::kReceiving) {
                return false;
            }
            // 只有完整输入的可信授权入口可跨越此状态；与取消在同一个账本锁下竞争。
            m_delivery = TaskDeliveryState::kInputReady;
            m_executionClaimed = true;
            m_delivery = TaskDeliveryState::kAuthorized;
            return true;
        }
        TaskDeliveryState Delivery() const { return m_delivery; }
        void Publish(const std::shared_ptr<Task>& task, std::function<void()> cancelDelivery, std::uint64_t sequence)
        {
            m_task = task;
            m_cancelDelivery = std::move(cancelDelivery);
            m_publishSequence = sequence;
            m_delivery = TaskDeliveryState::kQueued;
        }
        std::uint64_t PublishSequence() const { return m_publishSequence; }
        bool HasTask() const { return !m_task.expired(); }
        std::shared_ptr<Task> LockTask() const { return m_task.lock(); }
        void Offer(const std::string& fetchId)
        {
            m_fetchId = fetchId;
            m_delivery = TaskDeliveryState::kOffered;
        }
        const std::string& FetchId() const { return m_fetchId; }
        bool Connect()
        {
            if (m_delivery != TaskDeliveryState::kOffered || IsClosed()) {
                return false;
            }
            m_delivery = TaskDeliveryState::kReceiving;
            return true;
        }
        std::function<void()> TakeDeliveryCancel() { return std::exchange(m_cancelDelivery, {}); }
        const TaskReport* ResultReport() const
        {
            if (m_delivery == TaskDeliveryState::kReported && m_deliveredReport) {
                return &m_deliveredReport.value();
            }
            return nullptr;
        }
        const std::optional<TaskReport>& DeliveredReport() const { return m_deliveredReport; }
        const std::optional<ExecutionCode>& ClassifiedFailureCode() const { return m_classifiedFailureCode; }
        void RecordClassifiedFailure(ExecutionCode code)
        {
            if (!m_classifiedFailureCode && !m_deliveredReport) {
                m_classifiedFailureCode = code;
            }
        }
        void RecordDelivered(const TaskReport& result)
        {
            if (!m_deliveredReport) {
                m_deliveredReport = result;
                if (m_delivery != TaskDeliveryState::kCancelled) {
                    m_delivery = TaskDeliveryState::kResultReceived;
                }
            }
        }
        void ConfirmResultReport() { m_delivery = TaskDeliveryState::kReported; }
        bool IsClosed() const { return m_logicalClosed || m_stopReason.has_value(); }
        bool ExecutionClaimed() const { return m_executionClaimed; }
        void RecordPluginReport() { m_pluginReportedExit = true; }
        void RecordReportAcknowledged() { m_reportAcknowledged = true; }
        bool PluginReportedExit() const { return m_pluginReportedExit; }
        bool ReportAcknowledged() const { return m_reportAcknowledged; }
        bool CanDiscard() const
        {
            const bool deliveryConfirmed = m_delivery == TaskDeliveryState::kPrepared ||
                                           m_delivery == TaskDeliveryState::kReported ||
                                           m_delivery == TaskDeliveryState::kCancelled;
            return IsDrained() && deliveryConfirmed && m_reportAcknowledged &&
                   (!m_executionClaimed || m_pluginReportedExit);
        }
        bool NeedsObservation() const { return !IsDrained() || !m_reportAcknowledged; }
        execution_contract::ExecutionPhase Phase() const { return m_phase; }
        const std::optional<ExecutionCode>& StopReason() const { return m_stopReason; }
        void RecordTransportDrain() { m_transportDrained = true; }
        void Observe(const execution_contract::ExecutionState& observed)
        {
            m_phase = std::max(m_phase, observed.phase);
            if (!m_terminalCode) {
                m_terminalCode = observed.terminalCode;
            }
            if (observed.progress && execution_contract::IsNewerProgressRevision(*observed.progress, m_progress)) {
                m_progress = observed.progress;
            }
        }
        bool IsDrained() const { return m_phase == execution_contract::ExecutionPhase::kDrained && m_transportDrained; }
        bool ReleaseComputeCredit()
        {
            if (IsDrained() && m_computeCredit) {
                m_computeCredit = false;
                return true;
            }
            return false;
        }
        std::shared_ptr<PluginReservation> TakeReleasedReservation()
        {
            if (IsDrained()) {
                return std::move(m_reservation);
            }
            return {};
        }
        execution_contract::ExecutionState State() const
        {
            auto visiblePhase = m_phase;
            if (m_phase == execution_contract::ExecutionPhase::kDrained && !m_transportDrained) {
                visiblePhase = execution_contract::ExecutionPhase::kReturned;
            }
            return {taskId, visiblePhase, m_terminalCode, m_stopReason, m_progress};
        }
        execution_contract::ExecutionState ReportState() const
        {
            // 向控制端报告真实执行事实；本机通信尾部仍由 IsDrained 独立约束资源回收。
            return {taskId, m_phase, m_terminalCode, m_stopReason, m_progress};
        }
        void LogPending() const
        {
            ERRLOG(
                "待排空任务 task=%s raw_phase=%d transport_drained=%d plugin_exit=%d report_ack=%d "
                "delivery=%d task_expired=%d task_owners=%ld",
                taskId, static_cast<int>(m_phase), m_transportDrained, m_pluginReportedExit, m_reportAcknowledged,
                static_cast<int>(m_delivery), m_task.expired(), m_task.use_count()
            );
        }
        ExecutionObservation Observation() const
        {
            return {taskId, token, m_phase, m_stopReason, deadline, m_executionClaimed};
        }

        std::string taskId;
        std::string controlInstanceId;
        std::string rootTaskId;
        PluginOperationKind kind = PluginOperationKind::kCompute;
        node_execution::RuntimeToken token;
        node_execution::TimePoint deadline;
        PluginSelection selection;
        std::string requestId;
        std::size_t inputSize = 0;
        std::size_t maxResultSize = 0;
        PayloadEncoding inputEncoding = PayloadEncoding::kUnspecified;
        PayloadEncoding outputEncoding = PayloadEncoding::kUnspecified;
        std::string requesterInstanceId;
        node_execution::TimePoint lastChecked = node_execution::TimePoint::min();

    private:
        bool m_executionClaimed = false;
        bool m_pluginReportedExit = false;
        bool m_reportAcknowledged = false;
        bool m_logicalClosed = false;
        bool m_transportDrained = false;
        bool m_computeCredit = false;
        execution_contract::ExecutionPhase m_phase = execution_contract::ExecutionPhase::kAccepted;
        std::optional<ExecutionCode> m_terminalCode;
        std::optional<ExecutionCode> m_stopReason;
        std::optional<execution_contract::ExecutionProgress> m_progress;
        std::shared_ptr<PluginReservation> m_reservation;
        TaskDeliveryState m_delivery = TaskDeliveryState::kPrepared;
        std::weak_ptr<Task> m_task;
        std::function<void()> m_cancelDelivery;
        std::uint64_t m_publishSequence = 0;
        std::string m_fetchId;
        std::optional<TaskReport> m_deliveredReport;
        // 本任务正式错误政策改写前的原码；结果确认不能凭相似的其他失败码推导同一报告。
        std::optional<ExecutionCode> m_classifiedFailureCode;
    };
    void PublishState(const execution_contract::ExecutionState& state) noexcept
    {
        std::string expectedControlInstanceId;
        node_execution::RuntimeToken expectedPlugin;
        {
            std::lock_guard<bthread::Mutex> lock(mutex);
            const auto found = tasks.find(state.taskId);
            if (found == tasks.end()) {
                return;
            }
            expectedControlInstanceId = found->second.controlInstanceId;
            expectedPlugin = found->second.token;
        }
        bool acknowledged = false;
        try {
            acknowledged = report && report(state, expectedControlInstanceId);
        } catch (...) {
            WARNLOG("执行状态报告失败，保留准确事实等待重试");
        }
        if (state.phase == execution_contract::ExecutionPhase::kDrained) {
            std::lock_guard<bthread::Mutex> lock(mutex);
            const auto current = tasks.find(state.taskId);
            if (current != tasks.end() && current->second.taskId == state.taskId &&
                current->second.controlInstanceId == expectedControlInstanceId &&
                current->second.token.instanceId == expectedPlugin.instanceId &&
                current->second.token.rpcEndpoint == expectedPlugin.rpcEndpoint) {
                if (acknowledged) {
                    current->second.RecordReportAcknowledged();
                }
                // 查询可能先于插件主动报告取得 Drained；保留已接管事实，确认迟到的报告后再删除。
                if (current->second.CanDiscard()) {
                    RememberRetiredPluginReport(current->second);
                    tasks.erase(current);
                    condition.notify_all();
                }
            }
        }
    }
    // 调用方持有账本锁；独立的执行和传输事实均确认后才领取资源，析构仍在锁外。
    std::shared_ptr<PluginReservation> ReleaseDrainedResources(LocalTask& record)
    {
        if (record.ReleaseComputeCredit()) {
            --computeInvocations;
        }
        return record.TakeReleasedReservation();
    }

    bool CancelTask(const std::string& taskId, ExecutionCode reason, bool onlyBeforeAuthorization = false)
    {
        node_execution::RuntimeToken token;
        std::shared_ptr<Task> task;
        std::function<void()> cancelDelivery;
        bool wasNotStarted = false;
        bool executionExited = false;
        {
            std::lock_guard<bthread::Mutex> lock(mutex);
            const auto found = tasks.find(taskId);
            if (found == tasks.end()) {
                return false;
            }
            auto& record = found->second;
            if (onlyBeforeAuthorization && record.ExecutionClaimed()) {
                return false;
            }
            if (record.IsDrained()) {
                return true;
            }
            wasNotStarted = !record.ExecutionClaimed();
            executionExited = record.Phase() == execution_contract::ExecutionPhase::kDrained;
            record.RequestCancel(reason);
            record.Complete(reason, wasNotStarted);
            token = record.token;
            task = record.LockTask();
            cancelDelivery = record.TakeDeliveryCancel();
            condition.notify_all();
        }
        if (cancelDelivery) {
            try {
                cancelDelivery();
            } catch (...) {
                WARNLOG("任务投递取消异常，保留终态与真实通信尾部");
            }
        }
        if (wasNotStarted) {
            if (task) {
                task->Complete(
                    {execution_contract::ExecutionFailure{
                         reason, {}, std::nullopt, execution_contract::ExecutionFact::kNotStarted
                     },
                     "任务在执行授权前结束"}
                );
            }
        } else if (!executionExited) {
            RequestCancellation(token, taskId, reason);
        }
        return true;
    }

    bool ObserveExecution(
        const execution_contract::ExecutionState& observed, const std::string* reporterInstanceId = nullptr
    )
    {
        std::shared_ptr<PluginReservation> releasing;
        execution_contract::ExecutionState visible;
        {
            std::lock_guard<bthread::Mutex> lock(mutex);
            const auto found = tasks.find(observed.taskId);
            if (found == tasks.end() || found->second.taskId != observed.taskId) {
                if (reporterInstanceId && !reporterInstanceId->empty() &&
                    observed.phase == execution_contract::ExecutionPhase::kDrained) {
                    const auto retired = retiredPluginReports.find(observed.taskId);
                    if (retired != retiredPluginReports.end() && retired->second == *reporterInstanceId) {
                        return true;
                    }
                    return false;
                }
                return false;
            }
            auto& record = found->second;
            if (reporterInstanceId) {
                if (!reporterInstanceId->empty() && record.token.instanceId != *reporterInstanceId) {
                    return false;
                }
                if (observed.phase == execution_contract::ExecutionPhase::kDrained) {
                    record.RecordPluginReport();
                }
            }
            record.Observe(observed);
            releasing = ReleaseDrainedResources(record);
            visible = record.ReportState();
            condition.notify_all();
        }
        releasing.reset();
        PublishState(visible);
        return true;
    }

    void RememberRetiredPluginReport(const LocalTask& record) noexcept
    {
        if (limits.maxTaskRecords == 0 || !record.ReportAcknowledged()) {
            return;
        }
        try {
            if (retiredPluginReports.find(record.taskId) != retiredPluginReports.end()) {
                return;
            }
            retiredPluginReportOrder.emplace_back(record.taskId, record.token.instanceId);
            try {
                retiredPluginReports.emplace(record.taskId, record.token.instanceId);
            } catch (...) {
                retiredPluginReportOrder.pop_back();
                throw;
            }
            if (retiredPluginReportOrder.size() > limits.maxTaskRecords) {
                const auto& oldest = retiredPluginReportOrder.front();
                const auto cached = retiredPluginReports.find(oldest.first);
                if (cached != retiredPluginReports.end() && cached->second == oldest.second) {
                    retiredPluginReports.erase(cached);
                }
                retiredPluginReportOrder.pop_front();
            }
        } catch (...) {
            WARNLOG("执行报告幂等回执缓存写入失败，重复报告可能无法确认");
        }
    }

    void RequestCancellation(
        const node_execution::RuntimeToken& token, const std::string& taskId, ExecutionCode reason
    ) noexcept
    {
        try {
            if (cancel) {
                cancel(token, taskId, reason);
            }
        } catch (...) {
            WARNLOG("执行取消端口异常，保留停止原因等待重试");
        }
    }
    void DrainTransport(const std::string& taskId) noexcept
    {
        try {
            std::optional<execution_contract::ExecutionState> state;
            std::shared_ptr<PluginReservation> releasing;
            {
                std::lock_guard<bthread::Mutex> lock(mutex);
                const auto found = tasks.find(taskId);
                if (found == tasks.end() || found->second.taskId != taskId) {
                    return;
                }
                auto& record = found->second;
                record.RecordTransportDrain();
                releasing = ReleaseDrainedResources(record);
                state = record.ReportState();
                condition.notify_all();
            }
            releasing.reset();
            if (state) {
                PublishState(*state);
            }
        } catch (...) {
            ERRLOG("传输尾部报告异常，实际排空事实留在账本供监视通道收敛");
        }
    }
    void PollExecution(const ExecutionObservation& record)
    {
        {
            std::lock_guard<bthread::Mutex> lock(mutex);
            const auto current = tasks.find(record.taskId);
            if (monitorStopped || current == tasks.end() ||
                current->second.token.instanceId != record.token.instanceId) {
                return;
            }
        }
        const bool currentPlugin = plugins.IsCurrent(record.token);
        if (!record.executionClaimed && record.phase != execution_contract::ExecutionPhase::kDrained) {
            if (!currentPlugin || node_execution::TimePoint::clock::now() >= record.deadline) {
                // 快照之后可能已经授予执行权；取消和领取授权在同一账本锁下复核。
                const bool onlyBeforeAuthorization = true;
                CancelTask(
                    record.taskId, currentPlugin ? ExecutionCode::kTimeout : ExecutionCode::kCancelled,
                    onlyBeforeAuthorization
                );
            }
            return;
        }
        if (record.stopReason && record.phase != execution_contract::ExecutionPhase::kDrained) {
            RequestCancellation(record.token, record.taskId, *record.stopReason);
        }
        if (record.phase != execution_contract::ExecutionPhase::kDrained && query && currentPlugin) {
            try {
                const auto observed = query(record.token, record.taskId);
                if (observed && observed->taskId == record.taskId && ObserveExecution(*observed)) {
                    return;
                }
            } catch (...) {
                WARNLOG("执行查询端口异常，保留未知退出事实等待重试");
            }
        }
        std::optional<execution_contract::ExecutionState> currentState;
        {
            std::lock_guard<bthread::Mutex> lock(mutex);
            const auto found = tasks.find(record.taskId);
            if (found != tasks.end() && found->second.taskId == record.taskId) {
                currentState = found->second.ReportState();
            }
        }
        if (currentState) {
            PublishState(*currentState);
        }
    }

    void JoinObservers()
    {
        if (monitor.joinable()) {
            monitor.join();
        }
        for (auto& worker : observationWorkers) {
            if (worker.joinable()) {
                worker.join();
            }
        }
    }

    void ObserveQueued() noexcept
    {
        while (true) {
            ExecutionObservation observation;
            {
                std::unique_lock<bthread::Mutex> lock(mutex);
                while (!monitorStopped && observations.empty()) {
                    condition.wait(lock);
                }
                if (monitorStopped) {
                    return;
                }
                observation = std::move(observations.front());
                observations.pop_front();
            }
            try {
                PollExecution(observation);
            } catch (...) {
                WARNLOG("执行事实收敛端口异常，保留记录等待重试");
            }
            std::lock_guard<bthread::Mutex> lock(mutex);
            observingPlugins.erase(observation.token.instanceId);
            condition.notify_all();
        }
    }

    void Monitor() noexcept
    {
        while (true) {
            try {
                {
                    std::lock_guard<bthread::Mutex> lock(mutex);
                    if (monitorStopped) {
                        return;
                    }
                    const auto now = node_execution::TimePoint::clock::now();
                    std::unordered_map<std::string, LocalTask*> perPlugin;
                    for (auto& [id, record] : tasks) {
                        (void)id;
                        if (!record.NeedsObservation() || (!report && record.IsDrained()) ||
                            observingPlugins.count(record.token.instanceId) != 0 ||
                            record.lastChecked + std::chrono::milliseconds(20) > now) {
                            continue;
                        }
                        const auto candidate = perPlugin.emplace(record.token.instanceId, &record);
                        auto& earliest = candidate.first->second;
                        if (record.lastChecked < earliest->lastChecked ||
                            (record.lastChecked == earliest->lastChecked && record.taskId < earliest->taskId)) {
                            earliest = &record;
                        }
                    }
                    std::vector<LocalTask*> candidates;
                    for (const auto& [pluginId, record] : perPlugin) {
                        static_cast<void>(pluginId);
                        candidates.push_back(record);
                    }
                    const auto count = std::min(kMaxQueuedObservations - observations.size(), candidates.size());
                    std::partial_sort(
                        candidates.begin(), candidates.begin() + count, candidates.end(),
                        [](const auto* left, const auto* right) {
                            if (left->lastChecked != right->lastChecked) {
                                return left->lastChecked < right->lastChecked;
                            }
                            return left->taskId < right->taskId;
                        }
                    );
                    for (std::size_t index = 0; index < count; ++index) {
                        auto observation = candidates[index]->Observation();
                        observingPlugins.insert(observation.token.instanceId);
                        try {
                            observations.push_back(std::move(observation));
                        } catch (...) {
                            observingPlugins.erase(candidates[index]->token.instanceId);
                            throw;
                        }
                        candidates[index]->lastChecked = now;
                    }
                    condition.notify_all();
                }
            } catch (...) {
                ERRLOG("执行监视异常，保留账本并等待下一轮收敛");
            }
            std::unique_lock<bthread::Mutex> lock(mutex);
            if (monitorStopped) {
                return;
            }
            condition.wait_until(
                lock, WallDeadline(node_execution::TimePoint::clock::now() + std::chrono::milliseconds(10))
            );
        }
    }
    std::string nodeInstanceId;
    std::function<std::string()> controlInstanceId;
    execution_contract::TaskExecutionAuthorizer authorize;
    std::unordered_map<std::string, LocalTask> tasks;
    std::unordered_map<std::string, std::string> retiredPluginReports;
    std::deque<std::pair<std::string, std::string>> retiredPluginReportOrder;
    mutable bthread::Mutex mutex;
    bthread::ConditionVariable condition;
    ExecutionAdmission admission;
    NodeExecutionOptions limits;
    std::size_t computeInvocations = 0;
    ExecutionQueryPort query;
    ExecutionCancelPort cancel;
    ExecutionReportPort report;
    static constexpr std::size_t kObservationWorkers = 4;
    static constexpr std::size_t kMaxQueuedObservations = 8;
    std::thread monitor;
    std::array<std::thread, kObservationWorkers> observationWorkers;
    std::deque<ExecutionObservation> observations;
    std::unordered_set<std::string> observingPlugins;
    std::unordered_map<std::string, std::string> waitingPlugins;
    std::uint64_t publishSequence = 0;
    bool monitorStopped = false;
    std::mutex stopMutex;
    std::optional<node_execution::TimePoint> stopDeadline;
    bool stopFailureLogged = false;
};

NodeExecutionService::NodeExecutionService(NodeExecutionOptions options, PluginService& plugins)
    : m_impl(std::make_shared<Impl>(std::move(options), plugins))
{
}
NodeExecutionService::~NodeExecutionService()
{
    if (!Stop()) {
        {
            std::lock_guard<bthread::Mutex> lock(m_impl->mutex);
            m_impl->monitorStopped = true;
            m_impl->condition.notify_all();
        }
        m_impl->JoinObservers();
    }
}

void NodeExecutionService::ConfigureTasks(
    std::string nodeInstanceId, std::function<std::string()> controlInstanceId,
    execution_contract::TaskExecutionAuthorizer authorize
)
{
    std::lock_guard<bthread::Mutex> lock(m_impl->mutex);
    if (m_impl->admission.State() != NodeExecutionState::kCreated) {
        throw std::logic_error("节点 taskId 装配必须先于启动");
    }
    m_impl->nodeInstanceId = std::move(nodeInstanceId);
    m_impl->controlInstanceId = std::move(controlInstanceId);
    m_impl->authorize = std::move(authorize);
}

std::optional<ExecutionOutcome> NodeExecutionService::ValidateCaller(
    const std::string& taskId, const std::string& requesterInstanceId
) const
{
    Impl::LocalTask binding;
    {
        std::lock_guard<bthread::Mutex> lock(m_impl->mutex);
        const auto found = m_impl->tasks.find(taskId);
        if (m_impl->admission.State() != NodeExecutionState::kRunning || found == m_impl->tasks.end() ||
            found->second.IsClosed() || found->second.kind != PluginOperationKind::kWorkflow ||
            !found->second.ExecutionClaimed() ||
            (!requesterInstanceId.empty() && requesterInstanceId != found->second.token.instanceId)) {
            return ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "本机父任务未登记、已关闭或调用实例不符");
        }
        binding = found->second;
    }
    if (node_execution::TimePoint::clock::now() >= binding.deadline) {
        return ExecutionOutcome::Failed(ExecutionCode::kTimeout, "本机父执行期限已到");
    }
    if (!m_impl->controlInstanceId || binding.controlInstanceId != m_impl->controlInstanceId() ||
        !m_impl->plugins.IsCurrent(binding.token)) {
        return ExecutionOutcome::Failed(ExecutionCode::kInstanceMismatch, "父插件或控制进程代次已失效");
    }
    return std::nullopt;
}
std::optional<ExecutionOutcome> NodeExecutionService::PrepareChild(execution_contract::ChildInvocation& invocation
) const
{
    execution_contract::ChildCallMetadata source;
    source.callerTaskId = invocation.callerTaskId;
    source.requesterInstanceId = invocation.requesterInstanceId;
    source.callerPluginInstanceId = invocation.callerPluginInstanceId;
    if (auto failure = PrepareChild(source)) {
        return failure;
    }
    invocation.expectedControlInstanceId = source.expectedControlInstanceId;
    invocation.expectedNodeInstanceId = source.expectedNodeInstanceId;
    invocation.callerPluginInstanceId = source.callerPluginInstanceId;
    invocation.requesterInstanceId = source.requesterInstanceId;
    return std::nullopt;
}
std::optional<ExecutionOutcome> NodeExecutionService::PrepareChild(execution_contract::ChildCallMetadata& invocation
) const
{
    if (invocation.callerTaskId.empty()) {
        return ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "缺少父任务");
    }
    if (auto failure = ValidateCaller(invocation.callerTaskId, invocation.requesterInstanceId)) {
        return failure;
    }
    std::lock_guard<bthread::Mutex> lock(m_impl->mutex);
    const auto found = m_impl->tasks.find(invocation.callerTaskId);
    if (found == m_impl->tasks.end() || found->second.IsClosed()) {
        return ExecutionOutcome::Failed(ExecutionCode::kCancelled, "父任务在准备转发期间关闭");
    }
    if (!invocation.callerPluginInstanceId.empty() &&
        invocation.callerPluginInstanceId != found->second.token.instanceId) {
        return ExecutionOutcome::Failed(ExecutionCode::kInstanceMismatch, "子调用来源插件与父绑定不符");
    }
    if ((!invocation.expectedControlInstanceId.empty() &&
         invocation.expectedControlInstanceId != found->second.controlInstanceId) ||
        (!invocation.expectedNodeInstanceId.empty() && invocation.expectedNodeInstanceId != m_impl->nodeInstanceId)) {
        return ExecutionOutcome::Failed(ExecutionCode::kInstanceMismatch, "子调用父节点或所属控制代次不符");
    }
    if (invocation.call.remainingTimeout != 0) {
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
                                   found->second.deadline - node_execution::TimePoint::clock::now()
        )
                                   .count();
        if (remaining <= 0) {
            return ExecutionOutcome::Failed(ExecutionCode::kTimeout, "子调用准备结束前父期限已到");
        }
        invocation.call.remainingTimeout =
            std::min(invocation.call.remainingTimeout, static_cast<std::uint64_t>(remaining));
    }
    invocation.expectedControlInstanceId = found->second.controlInstanceId;
    invocation.expectedNodeInstanceId = m_impl->nodeInstanceId;
    invocation.callerPluginInstanceId = found->second.token.instanceId;
    invocation.requesterInstanceId = m_impl->nodeInstanceId;
    return std::nullopt;
}

std::optional<ExecutionOutcome> NodeExecutionService::ClaimExecution(
    execution_contract::ExecutionAuthorization& metadata
)
{
    if (metadata.binding.taskId.empty()) {
        return ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "插件执行缺少唯一控制 taskId");
    }
    const auto& taskId = metadata.binding.taskId;
    Impl::LocalTask binding;
    {
        std::lock_guard<bthread::Mutex> lock(m_impl->mutex);
        const auto found = m_impl->tasks.find(taskId);
        if (m_impl->admission.State() != NodeExecutionState::kRunning || found == m_impl->tasks.end() ||
            found->second.taskId != taskId || found->second.IsClosed()) {
            return ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "插件执行 taskId 没有本机控制登记");
        }
        binding = found->second;
    }
    const auto selected = metadata.selection;
    if (selected != binding.selection || metadata.requestId != binding.requestId ||
        metadata.inputSize != binding.inputSize || metadata.inputEncoding != binding.inputEncoding ||
        metadata.maxResultSize > binding.maxResultSize || metadata.binding.rootTaskId != binding.rootTaskId ||
        metadata.binding.nodeInstanceId != m_impl->nodeInstanceId ||
        metadata.binding.controlInstanceId != binding.controlInstanceId ||
        (!metadata.requesterInstanceId.empty() && metadata.requesterInstanceId != binding.token.instanceId) ||
        metadata.binding.pluginInstanceId != binding.token.instanceId) {
        return ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "插件执行合同、关联或预算与本机登记不符");
    }
    if (node_execution::TimePoint::clock::now() >= binding.deadline) {
        return ExecutionOutcome::Failed(ExecutionCode::kTimeout, "本机执行期限已到");
    }
    if (!m_impl->controlInstanceId || binding.controlInstanceId != m_impl->controlInstanceId() ||
        !m_impl->plugins.IsCurrent(binding.token)) {
        return ExecutionOutcome::Failed(ExecutionCode::kInstanceMismatch, "执行所属控制或插件实例代次已失效");
    }
    // 当前实例检查在锁外进行；领取时再核对登记未关闭，保证竞争请求只能领取一次。
    std::lock_guard<bthread::Mutex> lock(m_impl->mutex);
    const auto current = m_impl->tasks.find(taskId);
    if (m_impl->admission.State() != NodeExecutionState::kRunning || current == m_impl->tasks.end() ||
        current->second.taskId != taskId || current->second.IsClosed() || current->second.ExecutionClaimed()) {
        return ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "执行 taskId 已关闭或执行权已领取");
    }
    const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
        binding.deadline - node_execution::TimePoint::clock::now()
    );
    if (remaining.count() <= 0) {
        return ExecutionOutcome::Failed(ExecutionCode::kTimeout, "领取执行权前绑定期限已到");
    }
    metadata.remainingTimeout = std::min(metadata.remainingTimeout, static_cast<std::uint64_t>(remaining.count()));
    if (!current->second.ClaimExecution()) {
        return ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "执行权已经被领取或作用域已关闭");
    }
    return std::nullopt;
}

bool NodeExecutionService::Start()
{
    std::lock_guard<std::mutex> stopLock(m_impl->stopMutex);
    std::unique_lock<bthread::Mutex> lock(m_impl->mutex);
    if (!m_impl->admission.Start()) {
        return false;
    }
    m_impl->stopDeadline.reset();
    m_impl->stopFailureLogged = false;
    if ((m_impl->query || m_impl->cancel || m_impl->report) && !m_impl->monitor.joinable()) {
        m_impl->monitorStopped = false;
        try {
            for (auto& worker : m_impl->observationWorkers) {
                worker = std::thread([impl = m_impl] { impl->ObserveQueued(); });
            }
            m_impl->monitor = std::thread([impl = m_impl] { impl->Monitor(); });
        } catch (...) {
            m_impl->admission.BeginStop();
            m_impl->monitorStopped = true;
            m_impl->condition.notify_all();
            lock.unlock();
            m_impl->JoinObservers();
            return false;
        }
    }
    return true;
}

void NodeExecutionService::ConfigureLifecycle(
    ExecutionQueryPort query, ExecutionCancelPort cancel, ExecutionReportPort report
)
{
    std::lock_guard<bthread::Mutex> lock(m_impl->mutex);
    if (m_impl->admission.State() != NodeExecutionState::kCreated) {
        throw std::logic_error("执行状态端口必须在启动前装配");
    }
    m_impl->query = std::move(query);
    m_impl->cancel = std::move(cancel);
    m_impl->report = std::move(report);
}

bool NodeExecutionService::ReportExecutionState(
    execution_contract::ExecutionState state, const std::string& reporterInstanceId
)
{
    return m_impl->ObserveExecution(state, &reporterInstanceId);
}

std::optional<execution_contract::ExecutionState> NodeExecutionService::QueryExecutionState(const std::string& taskId
) const
{
    std::lock_guard<bthread::Mutex> lock(m_impl->mutex);
    const auto found = m_impl->tasks.find(taskId);
    if (found == m_impl->tasks.end() || found->second.taskId != taskId) {
        return std::nullopt;
    }
    return found->second.State();
}

std::vector<execution_contract::ExecutionState> NodeExecutionService::ExecutionStates() const
{
    std::lock_guard<bthread::Mutex> lock(m_impl->mutex);
    std::vector<execution_contract::ExecutionState> states;
    states.reserve(m_impl->tasks.size());
    for (const auto& [id, record] : m_impl->tasks) {
        (void)id;
        states.push_back(record.State());
    }
    return states;
}

bool NodeExecutionService::CancelExecution(const std::string& taskId, ExecutionCode reason)
{
    if (reason != ExecutionCode::kCancelled && reason != ExecutionCode::kTimeout &&
        reason != ExecutionCode::kStopping) {
        return false;
    }
    return m_impl->CancelTask(taskId, reason);
}

void NodeExecutionService::Close()
{
    m_impl->Close();
}
bool NodeExecutionService::Stop()
{
    return StopUntil(node_execution::TimePoint::clock::now() + m_impl->limits.shutdownTimeout);
}
bool NodeExecutionService::StopUntil(node_execution::TimePoint deadline)
{
    return m_impl->Stop(deadline);
}

struct NodeExecutionService::Task::Impl
{
    std::shared_ptr<NodeExecutionService::Impl::Call> call;
};
NodeExecutionService::Task::Task(std::shared_ptr<Task::Impl> impl)
    : m_impl(std::move(impl))
{
}
const node_execution::PluginTarget& NodeExecutionService::Task::Target() const noexcept
{
    return m_impl->call->reservation->Target();
}
const execution_contract::ExecutionAuthorization& NodeExecutionService::Task::Metadata() const noexcept
{
    return m_impl->call->metadata;
}
node_execution::TimePoint NodeExecutionService::Task::Deadline() const noexcept
{
    return m_impl->call->deadline;
}
bool NodeExecutionService::Task::Begin()
{
    return m_impl->call->Begin();
}
TaskReport NodeExecutionService::Task::ClassifyFailure(TaskReport report)
{
    const auto code = report.Code();
    if (code == ExecutionCode::kTransportFailure || code == ExecutionCode::kInstanceMismatch) {
        const auto owner = m_impl->call->owner;
        {
            std::lock_guard<bthread::Mutex> lock(owner->mutex);
            const auto found = owner->tasks.find(Metadata().binding.taskId);
            if (found != owner->tasks.end() && found->second.ExecutionClaimed()) {
                found->second.RecordClassifiedFailure(code);
            }
        }
        const auto& target = Target();
        const auto reason = code == ExecutionCode::kInstanceMismatch
                                ? node_execution::PluginRemovalReason::kCalculateInstanceMismatch
                                : node_execution::PluginRemovalReason::kCalculateTransportFailed;
        m_impl->call->owner->plugins.Remove({target.rpcEndpoint, target.instanceId}, reason);
        std::get<execution_contract::ExecutionFailure>(report.value).code = ExecutionCode::kUnavailable;
    }
    return report;
}

void NodeExecutionService::Task::Complete(TaskReport report)
{
    m_impl->call->CompleteReport(std::move(report));
}
void NodeExecutionService::Task::RecordDelivery(TaskReport report)
{
    const auto owner = m_impl->call->owner;
    const auto& metadata = Metadata();
    std::lock_guard<bthread::Mutex> lock(owner->mutex);
    const auto found = owner->tasks.find(metadata.binding.taskId);
    if (found == owner->tasks.end() || !found->second.ExecutionClaimed()) {
        return;
    }
    auto& record = found->second;
    if (const auto* delivered = std::get_if<TaskDelivered>(&report.value)) {
        if (delivered->encoding != record.outputEncoding || delivered->size > record.maxResultSize ||
            delivered->receipt.target != record.selection.release ||
            delivered->receipt.operation != record.selection.operation ||
            delivered->receipt.pluginInstanceId != record.token.instanceId) {
            return;
        }
    } else if (report.Code() == ExecutionCode::kSucceeded) {
        return;
    }
    record.RecordDelivered(report);
    record.Complete(report.Code(), report.WasNotStarted());
    owner->condition.notify_all();
}
std::variant<std::shared_ptr<NodeExecutionService::Task>, TaskReport> NodeExecutionService::PrepareTask(
    execution_contract::ExecutionAuthorization metadata, node_execution::TimePoint deadline
)
{
    auto rejected = std::make_shared<std::optional<TaskReport>>();
    auto call = m_impl->PrepareExecution(std::move(metadata), deadline, TaskReportDone{[rejected](TaskReport report) {
                                             rejected->emplace(std::move(report));
                                         }});
    auto& rejection = *rejected;
    if (rejection) {
        return std::move(*rejection);
    }
    if (!call) {
        return TaskReport{
            execution_contract::ExecutionFailure{
                ExecutionCode::kInternal, {}, std::nullopt, execution_contract::ExecutionFact::kNotStarted
            },
            "中转任务准备失败"
        };
    }
    call->done = TaskReportDone{[](TaskReport) {}};
    auto impl = std::make_shared<Task::Impl>();
    impl->call = std::move(call);
    return std::shared_ptr<Task>(new Task(std::move(impl)));
}

bool NodeExecutionService::PublishTask(std::shared_ptr<Task> task, std::function<void()> cancelDelivery)
{
    if (!task) {
        return false;
    }
    const auto& metadata = task->Metadata();
    const auto& target = task->Target();
    if (!m_impl->plugins.IsCurrent({target.rpcEndpoint, target.instanceId})) {
        return false;
    }
    std::lock_guard<bthread::Mutex> lock(m_impl->mutex);
    const auto found = m_impl->tasks.find(metadata.binding.taskId);
    if (m_impl->admission.State() != NodeExecutionState::kRunning || found == m_impl->tasks.end() ||
        found->second.IsClosed() || found->second.Delivery() != TaskDeliveryState::kPrepared ||
        found->second.token.instanceId != target.instanceId ||
        node_execution::TimePoint::clock::now() >= found->second.deadline) {
        return false;
    }
    found->second.Publish(task, std::move(cancelDelivery), ++m_impl->publishSequence);
    m_impl->condition.notify_all();
    return true;
}

std::variant<std::shared_ptr<NodeExecutionService::Task>, ExecutionOutcome> NodeExecutionService::FetchTask(
    const node_execution::RuntimeToken& plugin, node_execution::TimePoint deadline, std::function<bool()> cancelled,
    const std::string& fetchId
)
{
    const auto impl = m_impl;
    deadline = std::min(deadline, node_execution::TimePoint::clock::now() + std::chrono::seconds(30));
    if (!impl->plugins.IsCurrent(plugin)) {
        return ExecutionOutcome::Rejected(ExecutionCode::kInstanceMismatch, "领取插件实例已失效");
    }
    std::unique_lock<bthread::Mutex> lock(impl->mutex);
    if (!impl->waitingPlugins.emplace(plugin.instanceId, fetchId).second) {
        return ExecutionOutcome::Rejected(ExecutionCode::kUnavailable, "本插件实例已有等待领取请求");
    }
    struct Waiter
    {
        Impl& owner;
        std::unique_lock<bthread::Mutex>& lock;
        const std::string& instanceId;
        ~Waiter()
        {
            if (!lock.owns_lock()) {
                lock.lock();
            }
            owner.waitingPlugins.erase(instanceId);
            owner.condition.notify_all();
        }
    } waiter{*impl, lock, plugin.instanceId};
    const auto callerIsCancelled = [&] {
        try {
            return cancelled && cancelled();
        } catch (...) {
            WARNLOG("领取取消查询异常，按取消收敛本次请求");
            return true;
        }
    };
    while (true) {
        lock.unlock();
        const bool current = impl->plugins.IsCurrent(plugin);
        bool callerCancelled = callerIsCancelled();
        lock.lock();
        if (callerCancelled) {
            return ExecutionOutcome::Rejected(ExecutionCode::kCancelled, "领取调用方已取消");
        }
        if (!current) {
            return ExecutionOutcome::Rejected(ExecutionCode::kInstanceMismatch, "领取插件实例已失效");
        }
        if (impl->admission.State() != NodeExecutionState::kRunning) {
            return ExecutionOutcome::Rejected(ExecutionCode::kStopping, "节点已停止任务投递");
        }
        const auto now = node_execution::TimePoint::clock::now();
        Impl::LocalTask* candidate = nullptr;
        for (auto& [id, record] : impl->tasks) {
            static_cast<void>(id);
            if (record.token.instanceId != plugin.instanceId || record.token.rpcEndpoint != plugin.rpcEndpoint ||
                record.IsClosed() || record.Delivery() != TaskDeliveryState::kQueued || record.deadline <= now ||
                !record.HasTask()) {
                continue;
            }
            if (!candidate || record.PublishSequence() < candidate->PublishSequence()) {
                candidate = &record;
            }
        }
        if (candidate) {
            const auto taskId = candidate->taskId;
            lock.unlock();
            callerCancelled = callerIsCancelled();
            lock.lock();
            if (callerCancelled) {
                return ExecutionOutcome::Rejected(ExecutionCode::kCancelled, "领取回复前调用方已取消");
            }
            if (impl->admission.State() != NodeExecutionState::kRunning) {
                return ExecutionOutcome::Rejected(ExecutionCode::kStopping, "领取回复前节点已停止");
            }
            const auto confirmedAt = node_execution::TimePoint::clock::now();
            if (confirmedAt >= deadline) {
                return ExecutionOutcome::Rejected(ExecutionCode::kTimeout, "领取回复前期限已到");
            }
            const auto found = impl->tasks.find(taskId);
            if (found == impl->tasks.end() || found->second.IsClosed() ||
                found->second.Delivery() != TaskDeliveryState::kQueued || found->second.deadline <= confirmedAt) {
                continue;
            }
            auto task = found->second.LockTask();
            if (task) {
                found->second.Offer(fetchId);
                return task;
            }
            continue;
        }
        if (now >= deadline) {
            return ExecutionOutcome::Rejected(ExecutionCode::kTimeout, "长轮询领取期限已到");
        }
        // 插件目录有独立寿命，20ms重查租约；所有等待均重复校验谓词，不依赖通知次数。
        impl->condition.wait_until(lock, WallDeadline(std::min(deadline, now + std::chrono::milliseconds(20))));
    }
}

std::optional<std::shared_ptr<NodeExecutionService::Task>> NodeExecutionService::QueryTaskOffer(
    const node_execution::RuntimeToken& plugin, const std::string& fetchId, bool* fetchPending
) const
{
    if (fetchPending) {
        *fetchPending = false;
    }
    if (fetchId.empty() || !m_impl->plugins.IsCurrent(plugin)) {
        return std::nullopt;
    }
    std::lock_guard<bthread::Mutex> lock(m_impl->mutex);
    if (m_impl->admission.State() != NodeExecutionState::kRunning) {
        return std::nullopt;
    }
    const auto now = node_execution::TimePoint::clock::now();
    for (const auto& [id, record] : m_impl->tasks) {
        static_cast<void>(id);
        if (record.token.instanceId == plugin.instanceId && record.token.rpcEndpoint == plugin.rpcEndpoint &&
            record.FetchId() == fetchId && record.Delivery() == TaskDeliveryState::kOffered && !record.IsClosed() &&
            record.deadline > now) {
            if (auto task = record.LockTask()) {
                return task;
            }
        }
    }
    const auto waiting = m_impl->waitingPlugins.find(plugin.instanceId);
    if (fetchPending && waiting != m_impl->waitingPlugins.end() && waiting->second == fetchId) {
        *fetchPending = true;
    }
    return std::nullopt;
}

bool NodeExecutionService::ConnectTask(const std::string& taskId, const std::string& pluginInstanceId)
{
    std::unique_lock<bthread::Mutex> lock(m_impl->mutex);
    const auto found = m_impl->tasks.find(taskId);
    if (m_impl->admission.State() != NodeExecutionState::kRunning || found == m_impl->tasks.end() ||
        found->second.token.instanceId != pluginInstanceId ||
        found->second.deadline <= node_execution::TimePoint::clock::now()) {
        return false;
    }
    auto task = found->second.LockTask();
    if (!task || found->second.Delivery() != TaskDeliveryState::kOffered || !task->Begin()) {
        lock.unlock();
        return false;
    }
    const bool connected = found->second.Connect();
    lock.unlock();
    return connected;
}

std::optional<NodeExecutionService::TaskDeliveryState> NodeExecutionService::QueryDelivery(
    const std::string& taskId, const std::string& pluginInstanceId, bool* executionAuthorized
) const
{
    if (executionAuthorized) {
        *executionAuthorized = false;
    }
    std::lock_guard<bthread::Mutex> lock(m_impl->mutex);
    const auto found = m_impl->tasks.find(taskId);
    if (found == m_impl->tasks.end() || found->second.token.instanceId != pluginInstanceId) {
        return std::nullopt;
    }
    if (executionAuthorized) {
        *executionAuthorized = found->second.ExecutionClaimed();
    }
    return found->second.Delivery();
}

bool NodeExecutionService::ReportTaskResult(
    const std::string& taskId, const std::string& pluginInstanceId, const TaskReport& report
)
{
    std::shared_ptr<Task> task;
    std::function<void()> deliveryCapture;
    auto confirmedReport = report;
    {
        std::lock_guard<bthread::Mutex> lock(m_impl->mutex);
        const auto found = m_impl->tasks.find(taskId);
        if (found == m_impl->tasks.end() || found->second.token.instanceId != pluginInstanceId ||
            !found->second.ExecutionClaimed()) {
            return false;
        }
        auto& record = found->second;
        if (const auto* delivered = std::get_if<TaskDelivered>(&report.value)) {
            if (delivered->encoding != record.outputEncoding || delivered->size > record.maxResultSize ||
                delivered->receipt.target != record.selection.release ||
                delivered->receipt.operation != record.selection.operation ||
                delivered->receipt.pluginInstanceId != pluginInstanceId) {
                return false;
            }
        } else if (report.Code() == ExecutionCode::kSucceeded) {
            return false;
        }
        if (const auto originalCode = record.ClassifiedFailureCode()) {
            if (report.Code() != *originalCode) {
                return false;
            }
            std::get<execution_contract::ExecutionFailure>(confirmedReport.value).code = ExecutionCode::kUnavailable;
        }
        if (const auto* original = record.ResultReport()) {
            return SameReport(*original, confirmedReport);
        }
        const auto& deliveredReport = record.DeliveredReport();
        if ((record.Delivery() != TaskDeliveryState::kResultReceived &&
             record.Delivery() != TaskDeliveryState::kCancelled) ||
            !deliveredReport || !SameReport(deliveredReport.value(), confirmedReport)) {
            return false;
        }
        record.ConfirmResultReport();
        record.Complete(confirmedReport.Code(), confirmedReport.WasNotStarted());
        task = record.LockTask();
        deliveryCapture = record.TakeDeliveryCancel();
        if (record.CanDiscard()) {
            m_impl->RememberRetiredPluginReport(record);
            m_impl->tasks.erase(found);
        }
        m_impl->condition.notify_all();
    }
    // 已确认的投递取消捕获在锁外释放；不用它关闭成功结果传输。
    deliveryCapture = {};
    if (task) {
        task->Complete(std::move(confirmedReport));
    }
    return true;
}

std::optional<execution_contract::ExecutionAuthorization> NodeExecutionService::QueryTask(
    const std::string& taskId, const std::string& pluginInstanceId
) const
{
    std::lock_guard<bthread::Mutex> lock(m_impl->mutex);
    const auto found = m_impl->tasks.find(taskId);
    if (found == m_impl->tasks.end() || found->second.token.instanceId != pluginInstanceId) {
        return std::nullopt;
    }
    const auto& record = found->second;
    const auto remaining = std::max<std::int64_t>(
        0,
        std::chrono::duration_cast<std::chrono::milliseconds>(record.deadline - node_execution::TimePoint::clock::now())
            .count()
    );
    return execution_contract::ExecutionAuthorization{
        record.selection,
        {record.taskId, record.rootTaskId, record.controlInstanceId, m_impl->nodeInstanceId, record.token.instanceId},
        record.requestId,
        static_cast<std::uint64_t>(remaining),
        record.maxResultSize,
        record.inputSize,
        record.requesterInstanceId,
        record.inputEncoding
    };
}

bool NodeExecutionService::OwnsExecutionReport(const std::string& taskId, const std::string& pluginInstanceId) const
{
    if (pluginInstanceId.empty()) {
        return false;
    }
    std::lock_guard<bthread::Mutex> lock(m_impl->mutex);
    const auto active = m_impl->tasks.find(taskId);
    if (active != m_impl->tasks.end() && active->second.token.instanceId == pluginInstanceId) {
        return true;
    }
    const auto retired = m_impl->retiredPluginReports.find(taskId);
    return retired != m_impl->retiredPluginReports.end() && retired->second == pluginInstanceId;
}

NodeExecutionState NodeExecutionService::GetState() const
{
    std::lock_guard<bthread::Mutex> lock(m_impl->mutex);
    return m_impl->admission.State();
}
std::size_t NodeExecutionService::ActiveTaskCount() const
{
    std::lock_guard<bthread::Mutex> lock(m_impl->mutex);
    return m_impl->admission.ActiveCount();
}
std::size_t NodeExecutionService::MaxTaskCount() const
{
    return m_impl->admission.Capacity();
}
std::size_t NodeExecutionService::WaitingFetchCount() const
{
    std::lock_guard<bthread::Mutex> lock(m_impl->mutex);
    return m_impl->waitingPlugins.size();
}
NodeTaskDeliverySnapshot NodeExecutionService::CaptureDeliverySnapshot() const
{
    std::lock_guard<bthread::Mutex> lock(m_impl->mutex);
    NodeTaskDeliverySnapshot snapshot;
    snapshot.waitingFetch = m_impl->waitingPlugins.size();
    for (const auto& [id, record] : m_impl->tasks) {
        static_cast<void>(id);
        if (record.ExecutionClaimed()) {
            ++snapshot.executionClaimed;
        }
        if (record.Delivery() == TaskDeliveryState::kResultReceived && record.DeliveredReport()) {
            ++snapshot.pendingConfirmations;
        }
        switch (record.Delivery()) {
            case TaskDeliveryState::kPrepared:
                ++snapshot.prepared;
                break;
            case TaskDeliveryState::kQueued:
                ++snapshot.queued;
                break;
            case TaskDeliveryState::kOffered:
                ++snapshot.offered;
                break;
            case TaskDeliveryState::kReceiving:
                ++snapshot.receiving;
                break;
            case TaskDeliveryState::kInputReady:
                ++snapshot.inputReady;
                break;
            case TaskDeliveryState::kAuthorized:
                ++snapshot.authorized;
                break;
            case TaskDeliveryState::kResultReceived:
                ++snapshot.resultReceived;
                break;
            case TaskDeliveryState::kReported:
                ++snapshot.reported;
                break;
            case TaskDeliveryState::kCancelled:
                ++snapshot.cancelled;
                break;
        }
    }
    return snapshot;
}
}  // namespace dcp
