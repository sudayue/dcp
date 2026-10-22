/** @file NodeExecutionService.cpp
 * @brief 节点任务准入、统一活动许可与真实执行生命周期。
 */
#include "NodeExecutionService.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <deque>
#include <exception>
#include <limits>
#include <map>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include <bthread/condition_variable.h>
#include <bthread/mutex.h>
#include <butil/time.h>

#include "ExecutionAdmission.h"
#include "ExecutionTypes.h"
#include "contracts/ExecutionState.h"
#include "infra/identity/Uuid.h"
#include "infra/log/Log.h"
#include "transport/TaskExecution.h"

namespace dcp {
using execution_contract::ExecutionCode;
using execution_contract::ExecutionOutcome;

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

    Impl(NodeExecutionOptions options, PluginService& service)
        : plugins(service)
        , admission(options.maxTasks)
        , limits(options)
    {
        if (limits.maxActiveExecutions == 0) {
            throw std::invalid_argument("节点活动额度必须大于零");
        }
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

    std::variant<std::shared_ptr<Task>, TaskReport> PrepareTask(
        execution_contract::ExecutionAssignment metadata, std::size_t inputSize, node_execution::TimePoint deadline
    );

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
            return admission.IsDrained() && observingPlugins.empty() && (!report || tasks.empty()) &&
                   std::all_of(tasks.begin(), tasks.end(), [](const auto& entry) { return entry.second.IsDrained(); });
        };
        while (!isClean()) {
            const auto now = node_execution::TimePoint::clock::now();
            if (now >= deadline) {
                if (!stopFailureLogged) {
                    for (const auto& [id, record] : tasks) {
                        static_cast<void>(id);
                        record.LogPending();
                    }
                    stopFailureLogged = true;
                }
                return false;
            }
            const auto remainingNs = std::chrono::duration_cast<std::chrono::nanoseconds>(deadline - now).count();
            condition.wait_until(lock, butil::nanoseconds_from_now(remainingNs));
        }
        monitorStopped = true;
        condition.notify_all();
        lock.unlock();
        JoinObservers();
        lock.lock();
        observations.clear();
        waitingActivities.clear();
        observingPlugins.clear();
        admission.FinishStop();
        return true;
    }

    PluginService& plugins;
    struct ExecutionObservation
    {
        std::string taskId;
        node_execution::RuntimeToken token;
        std::string controlInstanceId;
        execution_contract::ExecutionPhase phase;
        std::optional<ExecutionCode> stopReason;
        node_execution::TimePoint deadline;
        bool executionClaimed;
    };
    /** @brief 同一次接纳形成的冻结绑定；通信捕获与执行账本共享，不持有正文或运行资源。 */
    struct AcceptedTask
    {
        execution_contract::ExecutionAssignment assignment;
        node_execution::PluginTarget target;
        node_execution::TimePoint authorizationDeadline;
        std::size_t activityLimit;
    };
    struct ActivityCandidate
    {
        std::uint64_t ticket;
        std::shared_ptr<const AcceptedTask> binding;
        bool eligible = false;
    };
    struct LocalTask
    {
        enum class ResultConfirmation
        {
            kRejected,
            kAlreadyConfirmed,
            kConfirmed,
        };

        explicit LocalTask(std::shared_ptr<const AcceptedTask> binding)
            : m_binding(std::move(binding))
        {
        }
        const execution_contract::ExecutionAssignment& Metadata() const { return m_binding->assignment; }
        const node_execution::PluginTarget& Target() const { return m_binding->target; }
        node_execution::TimePoint Deadline() const { return m_binding->authorizationDeadline; }
        void RetainReservation(std::shared_ptr<PluginReservation> reservation)
        {
            m_reservation = std::move(reservation);
        }
        void Complete(ExecutionCode code, bool wasNotStarted)
        {
            m_logicalClosed = true;
            WithdrawWaitingActivity();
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
            WithdrawWaitingActivity();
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
            m_executionClaimed = true;
            m_delivery = TaskDeliveryState::kAuthorized;
            return true;
        }
        TaskDeliveryState Delivery() const { return m_delivery; }
        void BeginDelivery(const std::shared_ptr<Task>& task, std::function<void()> cancelDelivery)
        {
            m_task = task;
            m_cancelDelivery = std::move(cancelDelivery);
            m_delivery = TaskDeliveryState::kReceiving;
        }
        std::shared_ptr<Task> LockTask() const { return m_task.lock(); }
        std::function<void()> TakeDeliveryCancel() { return std::exchange(m_cancelDelivery, {}); }
        const std::optional<TaskReport>& DeliveredReport() const { return m_deliveredReport; }
        void RecordClassifiedFailure(ExecutionCode code)
        {
            if (!m_classifiedFailureCode && !m_deliveredReport) {
                m_classifiedFailureCode = code;
            }
        }
        bool AcceptDeliveredReport(const TaskReport& result)
        {
            if (!m_executionClaimed || !MatchesResult(result)) {
                return false;
            }
            if (!m_deliveredReport) {
                m_deliveredReport = result;
                if (m_delivery != TaskDeliveryState::kCancelled) {
                    m_delivery = TaskDeliveryState::kResultReceived;
                }
            }
            Complete(result.Code(), result.WasNotStarted());
            return true;
        }
        ResultConfirmation ConfirmResultReport(TaskReport& result)
        {
            if (!m_executionClaimed || !MatchesResult(result)) {
                return ResultConfirmation::kRejected;
            }
            if (m_classifiedFailureCode) {
                if (result.Code() != *m_classifiedFailureCode) {
                    return ResultConfirmation::kRejected;
                }
                std::get<execution_contract::ExecutionFailure>(result.value).code = ExecutionCode::kUnavailable;
            }
            if (m_delivery == TaskDeliveryState::kReported && m_deliveredReport) {
                return *m_deliveredReport == result ? ResultConfirmation::kAlreadyConfirmed
                                                    : ResultConfirmation::kRejected;
            }
            if ((m_delivery != TaskDeliveryState::kResultReceived && m_delivery != TaskDeliveryState::kCancelled) ||
                !m_deliveredReport || *m_deliveredReport != result) {
                return ResultConfirmation::kRejected;
            }
            m_delivery = TaskDeliveryState::kReported;
            Complete(result.Code(), result.WasNotStarted());
            return ResultConfirmation::kConfirmed;
        }
        bool IsClosed() const { return m_logicalClosed || m_stopReason.has_value(); }
        bool ExecutionClaimed() const { return m_executionClaimed; }
        void RecordPluginReport() { m_pluginReportedExit = true; }
        void RecordReportAcknowledged() { m_reportAcknowledged = true; }
        void RetireControl() { m_controlRetired = true; }
        bool PluginReportedExit() const { return m_pluginReportedExit; }
        bool ReportAcknowledged() const { return m_reportAcknowledged; }
        bool ControlRetired() const { return m_controlRetired; }
        bool CanDiscard() const
        {
            const bool deliveryConfirmed = m_delivery == TaskDeliveryState::kPrepared ||
                                           m_delivery == TaskDeliveryState::kReported ||
                                           m_delivery == TaskDeliveryState::kCancelled;
            return IsDrained() && deliveryConfirmed && (m_reportAcknowledged || m_controlRetired) &&
                   (!m_executionClaimed || m_pluginReportedExit);
        }
        bool NeedsObservation() const { return !IsDrained() || (!m_reportAcknowledged && !m_controlRetired); }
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
        const std::optional<execution_contract::ExecutionActivityState>& Activity() const { return m_activity; }
        bool IsWaitingForActivity(std::uint64_t ticket) const
        {
            return m_activity && m_activity->phase == execution_contract::ExecutionActivityPhase::kWaiting &&
                   m_activityTicket == ticket;
        }
        ActivityCandidate CaptureActivity() const { return {m_activityTicket, m_binding}; }
        std::size_t ActivityLimit() const { return m_binding->activityLimit; }
        void WaitForActivity(std::uint64_t sequence, std::uint64_t ticket)
        {
            m_activity = execution_contract::ExecutionActivityState{
                sequence, execution_contract::ExecutionActivityPhase::kWaiting
            };
            m_activityTicket = ticket;
        }
        void GrantActivity()
        {
            if (m_activity) {
                m_activity->phase = execution_contract::ExecutionActivityPhase::kAcquired;
            }
        }
        void WithdrawWaitingActivity()
        {
            if (m_activity && m_activity->phase == execution_contract::ExecutionActivityPhase::kWaiting) {
                m_activity->phase = execution_contract::ExecutionActivityPhase::kReleased;
            }
        }
        void ReleaseActivity(std::uint64_t sequence)
        {
            m_activity = execution_contract::ExecutionActivityState{
                sequence, execution_contract::ExecutionActivityPhase::kReleased
            };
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
            return {Metadata().binding.taskId, visiblePhase, m_terminalCode, m_stopReason, m_progress};
        }
        execution_contract::ExecutionState ReportState() const
        {
            // 向控制端报告真实执行事实；本机通信尾部仍由 IsDrained 独立约束资源回收。
            return {Metadata().binding.taskId, m_phase, m_terminalCode, m_stopReason, m_progress};
        }
        void LogPending() const
        {
            ERRLOG(
                "待排空任务 task=%s raw_phase=%d transport_drained=%d plugin_exit=%d report_ack=%d "
                "delivery=%d task_expired=%d task_owners=%ld",
                Metadata().binding.taskId, static_cast<int>(m_phase), m_transportDrained, m_pluginReportedExit,
                m_reportAcknowledged, static_cast<int>(m_delivery), m_task.expired(), m_task.use_count()
            );
        }
        ExecutionObservation Observation() const
        {
            return {
                Metadata().binding.taskId,
                {Target().rpcEndpoint, Target().instanceId},
                Metadata().binding.controlInstanceId,
                m_phase,
                m_stopReason,
                Deadline(),
                m_executionClaimed
            };
        }

        node_execution::TimePoint lastChecked = node_execution::TimePoint::min();

    private:
        std::shared_ptr<const AcceptedTask> m_binding;
        bool MatchesResult(const TaskReport& result) const
        {
            if (const auto* delivered = std::get_if<TaskDelivered>(&result.value)) {
                return delivered->encoding == Target().operation.operation.outputEncoding &&
                       delivered->size <= Target().operation.maxResultBytes &&
                       delivered->receipt.target == Metadata().selection.release &&
                       delivered->receipt.operation == Metadata().selection.operation &&
                       delivered->receipt.pluginInstanceId == Target().instanceId;
            }
            return result.Code() != ExecutionCode::kSucceeded;
        }

        // 账本锁维护以下独立事实，不能按投递阶段推导真实执行退出：
        // delivery：授权前可取消，取消后仍可接管完整报告；Reported 只表示原报告确认。
        // logicalClosed：业务调用权限关闭，迟到确认不能改写已确定的 terminalCode。
        // phase / transportDrained：两者均退出才释放投递预留；活动额度在明确释放或真实 Drained 时归还。
        // reportAcknowledged / controlRetired：原控制端确认，或可信会话已确认另一控制代次；两者不是同一事实。
        // 插件主动退出、结果确认及真实排空始终独立满足后才能回收已授权记录。
        bool m_executionClaimed = false;
        bool m_pluginReportedExit = false;
        bool m_reportAcknowledged = false;
        bool m_controlRetired = false;
        bool m_logicalClosed = false;
        bool m_transportDrained = false;
        std::optional<execution_contract::ExecutionActivityState> m_activity;
        std::uint64_t m_activityTicket = 0;
        execution_contract::ExecutionPhase m_phase = execution_contract::ExecutionPhase::kAccepted;
        std::optional<ExecutionCode> m_terminalCode;
        std::optional<ExecutionCode> m_stopReason;
        std::optional<execution_contract::ExecutionProgress> m_progress;
        std::shared_ptr<PluginReservation> m_reservation;
        TaskDeliveryState m_delivery = TaskDeliveryState::kPrepared;
        std::weak_ptr<Task> m_task;
        std::function<void()> m_cancelDelivery;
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
            if (found->second.ControlRetired()) {
                if (found->second.CanDiscard()) {
                    RememberRetiredPluginReport(found->second);
                    tasks.erase(found);
                    condition.notify_all();
                }
                return;
            }
            expectedControlInstanceId = found->second.Metadata().binding.controlInstanceId;
            expectedPlugin = {found->second.Target().rpcEndpoint, found->second.Target().instanceId};
        }
        bool acknowledged = false;
        try {
            acknowledged = report && report(state, expectedControlInstanceId);
        } catch (...) {
            WARNLOG("执行状态报告失败，保留准确事实等待重试");
        }
        if (state.phase != execution_contract::ExecutionPhase::kDrained) {
            return;
        }
        std::lock_guard<bthread::Mutex> lock(mutex);
        const auto current = tasks.find(state.taskId);
        if (current == tasks.end() || current->second.Metadata().binding.taskId != state.taskId ||
            current->second.Metadata().binding.controlInstanceId != expectedControlInstanceId ||
            current->second.Target().instanceId != expectedPlugin.instanceId ||
            current->second.Target().rpcEndpoint != expectedPlugin.rpcEndpoint) {
            return;
        }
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
    // 调用方持有账本锁；独立的执行和传输事实均确认后才领取资源，析构仍在锁外。
    std::shared_ptr<PluginReservation> ReleaseDrainedResources(LocalTask& record)
    {
        if (record.Phase() == execution_contract::ExecutionPhase::kDrained && record.Activity()) {
            ReleaseActivityCredit(record);
        }
        return record.TakeReleasedReservation();
    }

    // 调用方持有账本锁；准确任务同时拥有节点与实例活动额度，归还责任只能消费一次。
    void ReleaseActivityCredit(LocalTask& record)
    {
        const auto& activity = record.Activity();
        if (!activity) {
            return;
        }
        if (activity->phase == execution_contract::ExecutionActivityPhase::kAcquired) {
            --activeExecutions;
            const auto instance = activeByInstance.find(record.Target().instanceId);
            if (instance != activeByInstance.end() && --instance->second == 0) {
                activeByInstance.erase(instance);
            }
        }
        record.ReleaseActivity(activity->sequence);
    }

    // 仅遍历等待索引，按申请顺序授予；控制端口在锁外读取，目录按账本 -> 目录的单向锁序复核。
    void GrantActivities()
    {
        std::vector<ActivityCandidate> candidates;
        {
            std::lock_guard<bthread::Mutex> lock(mutex);
            candidates.reserve(waitingActivities.size());
            for (auto waiting = waitingActivities.begin(); waiting != waitingActivities.end();) {
                const auto found = tasks.find(waiting->second);
                if (found == tasks.end() || !found->second.IsWaitingForActivity(waiting->first)) {
                    waiting = waitingActivities.erase(waiting);
                    continue;
                }
                candidates.push_back(found->second.CaptureActivity());
                ++waiting;
            }
        }
        if (candidates.empty()) {
            return;
        }
        const auto currentControl = controlInstanceId ? controlInstanceId() : std::string{};
        for (auto& candidate : candidates) {
            const auto& binding = *candidate.binding;
            candidate.eligible = binding.assignment.binding.controlInstanceId == currentControl &&
                                 plugins.IsCurrent({binding.target.rpcEndpoint, binding.target.instanceId});
        }

        std::lock_guard<bthread::Mutex> lock(mutex);
        const auto now = node_execution::TimePoint::clock::now();
        for (const auto& candidate : candidates) {
            const auto waiting = waitingActivities.find(candidate.ticket);
            if (waiting == waitingActivities.end()) {
                continue;
            }
            const auto found = tasks.find(candidate.binding->assignment.binding.taskId);
            if (found == tasks.end() || !found->second.IsWaitingForActivity(candidate.ticket)) {
                waitingActivities.erase(waiting);
                continue;
            }
            auto& record = found->second;
            // 锁外检查后复核同一申请；取消/期限只撤销 Waiting，不回收已授予的额度。
            if (!candidate.eligible || record.ControlRetired() || record.IsClosed() || now >= record.Deadline() ||
                admission.State() != NodeExecutionState::kRunning) {
                record.WithdrawWaitingActivity();
                waitingActivities.erase(waiting);
                continue;
            }
            const auto instance = activeByInstance.find(record.Target().instanceId);
            const auto instanceActive = instance == activeByInstance.end() ? 0 : instance->second;
            if (activeExecutions >= limits.maxActiveExecutions || instanceActive >= record.ActivityLimit()) {
                continue;
            }
            // 节点/实例额度仍在本锁下可用；目录复核作为授予线性化点，防止锁外采样后换代。
            // 目录不回调账本；所有目录通知在释放目录锁后交付，不能引入反向锁序。
            const bool currentPlugin = plugins.IsCurrent({record.Target().rpcEndpoint, record.Target().instanceId});
            // 目录查询可能等待其他目录操作；返回后不能沿用整批候选开始时的期限采样。
            if (!currentPlugin || node_execution::TimePoint::clock::now() >= record.Deadline()) {
                record.WithdrawWaitingActivity();
                waitingActivities.erase(waiting);
                continue;
            }
            // 分配先于无异常提交；实例满额只跳过本候选，不挡住其他实例。
            auto& acquiring = activeByInstance.try_emplace(record.Target().instanceId, 0).first->second;
            ++acquiring;
            ++activeExecutions;
            record.GrantActivity();
            waitingActivities.erase(waiting);
        }
        condition.notify_all();
    }

    // 调用方持有账本锁；锁外调度期间原申请可能释放、换序号或随已排空任务回收。
    execution_contract::ExecutionActivityState ReadActivity(const execution_contract::ExecutionActivityRequest& request
    ) const
    {
        const auto found = tasks.find(request.execution.taskId);
        if (found != tasks.end() && found->second.Target().instanceId == request.execution.pluginInstanceId) {
            const auto& activity = found->second.Activity();
            if (activity && activity->sequence == request.sequence) {
                return *activity;
            }
        }
        return {request.sequence, execution_contract::ExecutionActivityPhase::kReleased};
    }

    enum class ActivityAction
    {
        kAcquire,
        kQuery,
        kRelease,
    };

    execution_contract::ExecutionActivityResult UpdateActivity(
        const execution_contract::ExecutionActivityRequest& request, ActivityAction action
    )
    {
        using execution_contract::ExecutionActivityPhase;
        using execution_contract::ExecutionActivityState;
        const auto failure = [](ExecutionCode code, const char* message) {
            return execution_contract::ExecutionActivityError{
                execution_contract::ExecutionFailure::Create(code), message
            };
        };
        if (request.sequence == 0 || request.execution.taskId.empty() || request.execution.pluginInstanceId.empty() ||
            request.execution.nodeInstanceId.empty()) {
            return failure(ExecutionCode::kInvalidArgument, "活动许可缺少准确任务引用或有效序号");
        }
        std::unique_lock<bthread::Mutex> lock(mutex);
        if (request.execution.nodeInstanceId != nodeInstanceId) {
            return failure(ExecutionCode::kInstanceMismatch, "活动许可的节点代次不匹配");
        }
        const auto found = tasks.find(request.execution.taskId);
        if (found == tasks.end()) {
            const auto retired = retiredPluginReports.find(request.execution.taskId);
            if (action != ActivityAction::kAcquire && retired != retiredPluginReports.end() &&
                retired->second == request.execution.pluginInstanceId) {
                return ExecutionActivityState{request.sequence, ExecutionActivityPhase::kReleased};
            }
            return failure(ExecutionCode::kNotFound, "活动许可对应任务未知");
        }
        auto& record = found->second;
        if (record.Target().instanceId != request.execution.pluginInstanceId || !record.ExecutionClaimed()) {
            return failure(ExecutionCode::kInstanceMismatch, "活动许可的插件实例或执行授权不匹配");
        }
        const auto& activity = record.Activity();
        if (activity && request.sequence < activity->sequence) {
            return ExecutionActivityState{request.sequence, ExecutionActivityPhase::kReleased};
        }
        if (action == ActivityAction::kQuery) {
            if (!activity || request.sequence != activity->sequence) {
                return failure(ExecutionCode::kNotFound, "活动许可序号尚未建立");
            }
            if (activity->phase != ExecutionActivityPhase::kWaiting) {
                return *activity;
            }
            lock.unlock();
            GrantActivities();
            lock.lock();
            return ReadActivity(request);
        }
        const auto previousSequence = activity ? activity->sequence : 0;
        const bool isNext =
            previousSequence < std::numeric_limits<std::uint64_t>::max() && request.sequence == previousSequence + 1;
        if (request.sequence != previousSequence &&
            (!isNext || (activity && activity->phase != ExecutionActivityPhase::kReleased))) {
            return failure(ExecutionCode::kInvalidArgument, "活动许可必须先归还原序号再顺序申请");
        }
        if (action == ActivityAction::kRelease) {
            if (activity && request.sequence == activity->sequence) {
                ReleaseActivityCredit(record);
            } else {
                // 释放先于申请到达时留下墓碑，迟到申请只能观察 Released。
                record.ReleaseActivity(request.sequence);
            }
            condition.notify_all();
            lock.unlock();
            GrantActivities();
            lock.lock();
            return ReadActivity(request);
        }
        if (admission.State() != NodeExecutionState::kRunning || record.IsClosed()) {
            return failure(ExecutionCode::kStopping, "活动许可所属执行已经关闭");
        }
        if (node_execution::TimePoint::clock::now() >= record.Deadline()) {
            record.WithdrawWaitingActivity();
            return failure(ExecutionCode::kTimeout, "活动许可申请前任务期限已到");
        }
        if (isNext) {
            if (activityTicket == std::numeric_limits<std::uint64_t>::max()) {
                return failure(ExecutionCode::kUnavailable, "活动许可申请顺序已耗尽");
            }
            // 索引分配先成功，再发布同一序号和票号；失败不会留下无索引的等待状态。
            const auto nextTicket = activityTicket + 1;
            waitingActivities.emplace(nextTicket, request.execution.taskId);
            activityTicket = nextTicket;
            record.WaitForActivity(request.sequence, nextTicket);
        }
        lock.unlock();
        GrantActivities();
        lock.lock();
        return ReadActivity(request);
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
            token = {record.Target().rpcEndpoint, record.Target().instanceId};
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
            if (found == tasks.end() || found->second.Metadata().binding.taskId != observed.taskId) {
                if (!reporterInstanceId || reporterInstanceId->empty() ||
                    observed.phase != execution_contract::ExecutionPhase::kDrained) {
                    return false;
                }
                const auto retired = retiredPluginReports.find(observed.taskId);
                return retired != retiredPluginReports.end() && retired->second == *reporterInstanceId;
            }
            auto& record = found->second;
            if (reporterInstanceId) {
                if (!reporterInstanceId->empty() && record.Target().instanceId != *reporterInstanceId) {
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
        if (limits.maxTaskRecords == 0 || (!record.ReportAcknowledged() && !record.ControlRetired())) {
            return;
        }
        try {
            if (retiredPluginReports.find(record.Metadata().binding.taskId) != retiredPluginReports.end()) {
                return;
            }
            retiredPluginReportOrder.emplace_back(record.Metadata().binding.taskId, record.Target().instanceId);
            try {
                retiredPluginReports.emplace(record.Metadata().binding.taskId, record.Target().instanceId);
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
                if (found == tasks.end() || found->second.Metadata().binding.taskId != taskId) {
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
                current->second.Target().instanceId != record.token.instanceId) {
                return;
            }
        }
        // 快照先于锁外会话读取。只处理该快照的准确任务，不能用迟到旧采样退役随后接纳的新控制任务。
        const auto currentControl = controlInstanceId ? controlInstanceId() : std::string{};
        if (IsValidUuid(currentControl) && currentControl != record.controlInstanceId) {
            std::lock_guard<bthread::Mutex> lock(mutex);
            const auto current = tasks.find(record.taskId);
            if (current == tasks.end() ||
                current->second.Metadata().binding.controlInstanceId != record.controlInstanceId ||
                current->second.Target().instanceId != record.token.instanceId) {
                return;
            }
            current->second.RetireControl();
            if (current->second.CanDiscard()) {
                RememberRetiredPluginReport(current->second);
                tasks.erase(current);
                condition.notify_all();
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
            if (found != tasks.end() && found->second.Metadata().binding.taskId == record.taskId) {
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
                            observingPlugins.count(record.Target().instanceId) != 0 ||
                            record.lastChecked + std::chrono::milliseconds(20) > now) {
                            continue;
                        }
                        const auto candidate = perPlugin.emplace(record.Target().instanceId, &record);
                        auto& earliest = candidate.first->second;
                        if (record.lastChecked < earliest->lastChecked ||
                            (record.lastChecked == earliest->lastChecked &&
                             record.Metadata().binding.taskId < earliest->Metadata().binding.taskId)) {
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
                            return left->Metadata().binding.taskId < right->Metadata().binding.taskId;
                        }
                    );
                    for (std::size_t index = 0; index < count; ++index) {
                        auto observation = candidates[index]->Observation();
                        observingPlugins.insert(observation.token.instanceId);
                        try {
                            observations.push_back(std::move(observation));
                        } catch (...) {
                            observingPlugins.erase(candidates[index]->Target().instanceId);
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
            condition.wait_for(lock, 10000);
        }
    }
    std::string nodeInstanceId;
    std::function<std::string()> controlInstanceId;
    TaskBindingConfirmer authorize;
    std::unordered_map<std::string, LocalTask> tasks;
    std::unordered_map<std::string, std::string> retiredPluginReports;
    std::deque<std::pair<std::string, std::string>> retiredPluginReportOrder;
    mutable bthread::Mutex mutex;
    bthread::ConditionVariable condition;
    ExecutionAdmission admission;
    NodeExecutionOptions limits;
    std::size_t activeExecutions = 0;
    std::uint64_t activityTicket = 0;
    std::map<std::uint64_t, std::string> waitingActivities;
    std::unordered_map<std::string, std::size_t> activeByInstance;
    ExecutionQueryPort query;
    ExecutionCancelPort cancel;
    ExecutionReportPort report;
    static constexpr std::size_t kObservationWorkers = 4;
    static constexpr std::size_t kMaxQueuedObservations = 8;
    std::thread monitor;
    std::array<std::thread, kObservationWorkers> observationWorkers;
    std::deque<ExecutionObservation> observations;
    std::unordered_set<std::string> observingPlugins;
    bool monitorStopped = false;
    std::mutex stopMutex;
    std::optional<node_execution::TimePoint> stopDeadline;
    bool stopFailureLogged = false;
};

struct NodeExecutionService::Call
{
    enum class DispatchStage
    {
        kUnpublished,
        kPrepared,
        kForwarded,
        kCompleted,
    };
    Call(
        std::shared_ptr<Impl> service, Impl::Permit admitted, std::shared_ptr<const Impl::AcceptedTask> accepted,
        std::size_t bytes
    )
        : permit(std::move(admitted))
        , owner(std::move(service))
        , binding(std::move(accepted))
        , inputSize(bytes)
    {
    }
    ~Call()
    {
        if (stage != DispatchStage::kUnpublished) {
            if (stage == DispatchStage::kPrepared) {
                CompleteReport(
                    {execution_contract::ExecutionFailure{
                         ExecutionCode::kNotDispatched, {}, std::nullopt, execution_contract::ExecutionFact::kNotStarted
                     },
                     "中转准备后未派发"}
                );
            }
            reservation.reset();
            owner->DrainTransport(binding->assignment.binding.taskId);
        }
    }
    void CompleteReport(TaskReport report)
    {
        std::function<void()> deliveryCapture;
        {
            // 交付完成权与 BeginDelivery 使用同一账本锁，不再借假回调的空值编码状态。
            std::lock_guard<bthread::Mutex> lock(owner->mutex);
            if (stage == DispatchStage::kCompleted || stage == DispatchStage::kUnpublished) {
                return;
            }
            stage = DispatchStage::kCompleted;
            const auto found = owner->tasks.find(binding->assignment.binding.taskId);
            if (found != owner->tasks.end()) {
                if (!found->second.ExecutionClaimed() && !report.IsSucceeded()) {
                    // 本机账本证明从未授予执行权，流失联也不能保留可能运行的事实。
                    std::get<execution_contract::ExecutionFailure>(report.value).fact =
                        execution_contract::ExecutionFact::kNotStarted;
                    deliveryCapture = found->second.TakeDeliveryCancel();
                }
                found->second.Complete(report.Code(), report.WasNotStarted());
                if (!found->second.DeliveredReport()) {
                    found->second.CancelDelivery();
                }
                owner->condition.notify_all();
            }
        }
        // 本通知来自流自身的交付收口；再次取消会在握手拒绝回复前关闭上游流。
        // 主动取消由 CancelTask 发出，这里只在锁外释放已结束的取消捕获。
        deliveryCapture = {};
    }
    // 只由 BeginDelivery 在账本锁内消费；完成、主动取消与派发互斥。
    bool Begin()
    {
        if (stage != DispatchStage::kPrepared) {
            return false;
        }
        stage = DispatchStage::kForwarded;
        return true;
    }
    // 插件预留先于 Permit 释放；局部发起者也持有 Call，覆盖内联完成后的发起尾部。
    Impl::Permit permit;
    std::shared_ptr<Impl> owner;
    std::shared_ptr<PluginReservation> reservation;
    std::shared_ptr<const Impl::AcceptedTask> binding;
    std::size_t inputSize;  ///< 唯一流头的本地缓存，用于下游建流，不作为第二份输入声明。
    // 同一账本锁维护本跳派发/完成权；执行授权、结果接管和实际退出由 LocalTask 独立维护。
    DispatchStage stage = DispatchStage::kUnpublished;
};

std::variant<std::shared_ptr<NodeExecutionService::Task>, TaskReport> NodeExecutionService::Impl::PrepareTask(
    execution_contract::ExecutionAssignment metadata, std::size_t inputSize, node_execution::TimePoint deadline
)
{
    const auto reject = [](ExecutionOutcome failure) {
        if (!failure.ExecutionMayContinue()) {
            failure.ConfirmNotStarted();
        }
        return TaskReport{
            std::get<execution_contract::ExecutionFailure>(std::move(failure.value)), std::move(failure.message)
        };
    };
    try {
        auto permit = TryAcquire();
        if (!permit) {
            return reject(ExecutionOutcome::Rejected(ExecutionCode::kUnavailable, "Worker 未就绪或并发容量已满"));
        }
        if (node_execution::TimePoint::clock::now() >= deadline) {
            return reject(ExecutionOutcome::Failed(ExecutionCode::kTimeout, "请求期限已到，尚未向插件发送"));
        }
        if (metadata.binding.taskId.empty()) {
            return reject(ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "执行任务必须携带控制节点授权绑定")
            );
        }
        auto reserved = plugins.ReserveTarget(metadata.selection, inputSize, metadata.binding.pluginInstanceId);
        if (!reserved) {
            return reject(ExecutionOutcome::Failed(ExecutionCode::kNotFound, "没有符合精确发布、合同和容量的插件"));
        }
        auto reservation = std::make_shared<PluginReservation>(std::move(*reserved));
        const auto& target = reservation->Target();
        if (metadata.binding.nodeInstanceId != nodeInstanceId ||
            metadata.binding.pluginInstanceId != target.instanceId || !controlInstanceId ||
            metadata.binding.controlInstanceId != controlInstanceId()) {
            return reject(
                ExecutionOutcome::Failed(ExecutionCode::kInstanceMismatch, "执行 taskId 与当前节点、插件或操作不符")
            );
        }
        if (!authorize) {
            return reject(ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "节点未装配控制执行授权"));
        }
        if (auto failure = authorize(metadata, deadline)) {
            return reject(std::move(*failure));
        }
        // 控制确认是阻塞边界，随后再次核对当前代次、真实插件 token 和收紧后的期限。
        if (metadata.binding.controlInstanceId != controlInstanceId() ||
            !plugins.IsCurrent({target.rpcEndpoint, target.instanceId})) {
            return reject(ExecutionOutcome::Failed(ExecutionCode::kInstanceMismatch, "确认期间控制或插件代次已更换"));
        }
        if (node_execution::TimePoint::clock::now() >= deadline) {
            return reject(ExecutionOutcome::Failed(ExecutionCode::kTimeout, "控制确认后执行期限已到"));
        }
        // 任务句柄、固定元数据和记录中的可分配字段全部在发布前建立。
        // emplace 成功后只提交无异常的共享所有权、标记和计数，不再补写字符串身份。
        const auto activityLimit = plugins.ActivityLimit({target.rpcEndpoint, target.instanceId});
        if (!activityLimit || *activityLimit == 0) {
            return reject(ExecutionOutcome::Failed(ExecutionCode::kInstanceMismatch, "插件活动容量所属实例已失效"));
        }
        auto binding =
            std::make_shared<const AcceptedTask>(AcceptedTask{std::move(metadata), target, deadline, *activityLimit});
        auto call = std::make_shared<Call>(shared_from_this(), std::move(*permit), binding, inputSize);
        call->reservation = std::move(reservation);
        auto task = std::shared_ptr<Task>(new Task(call));
        LocalTask record(binding);
        record.RetainReservation(call->reservation);
        bool registered = false;
        {
            std::lock_guard<bthread::Mutex> lock(mutex);
            if (admission.State() == NodeExecutionState::kRunning && tasks.size() < limits.maxTaskRecords) {
                registered = tasks.emplace(call->binding->assignment.binding.taskId, std::move(record)).second;
                if (registered) {
                    call->stage = Call::DispatchStage::kPrepared;
                }
            }
        }
        if (!registered) {
            return reject(ExecutionOutcome::Failed(ExecutionCode::kUnavailable, "执行 taskId 重复或节点已关闭"));
        }
        return task;
    } catch (const std::exception& error) {
        return reject(
            ExecutionOutcome::Failed(ExecutionCode::kInternal, "无法准备插件执行：" + std::string(error.what()))
        );
    } catch (...) {
        return reject(ExecutionOutcome::Failed(ExecutionCode::kInternal, "准备插件执行发生未知异常"));
    }
}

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
    std::string nodeInstanceId, std::function<std::string()> controlInstanceId, TaskBindingConfirmer authorize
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

std::variant<execution_contract::ExecutionBinding, ExecutionOutcome> NodeExecutionService::ResolveCaller(
    const std::string& taskId, const std::string& requesterInstanceId
) const
{
    struct CallerSnapshot
    {
        execution_contract::ExecutionBinding binding;
        node_execution::RuntimeToken token;
        node_execution::TimePoint deadline;
    };
    CallerSnapshot snapshot;
    {
        std::lock_guard<bthread::Mutex> lock(m_impl->mutex);
        const auto found = m_impl->tasks.find(taskId);
        if (m_impl->admission.State() != NodeExecutionState::kRunning || found == m_impl->tasks.end() ||
            found->second.IsClosed() || !found->second.ExecutionClaimed() ||
            (!requesterInstanceId.empty() && requesterInstanceId != found->second.Target().instanceId)) {
            return ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "本机父任务未登记、已关闭或调用实例不符");
        }
        const auto& record = found->second;
        snapshot.binding = record.Metadata().binding;
        snapshot.token = {record.Target().rpcEndpoint, record.Target().instanceId};
        snapshot.deadline = record.Deadline();
    }
    if (node_execution::TimePoint::clock::now() >= snapshot.deadline) {
        return ExecutionOutcome::Failed(ExecutionCode::kTimeout, "本机父执行期限已到");
    }
    if (!m_impl->controlInstanceId || snapshot.binding.controlInstanceId != m_impl->controlInstanceId() ||
        !m_impl->plugins.IsCurrent(snapshot.token)) {
        return ExecutionOutcome::Failed(ExecutionCode::kInstanceMismatch, "父插件或控制进程代次已失效");
    }
    return std::move(snapshot.binding);
}
std::optional<ExecutionOutcome> NodeExecutionService::PrepareChild(dcp::TaskStreamChildRequest& invocation) const
{
    if (invocation.caller.taskId.empty()) {
        return ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "缺少父任务");
    }
    auto caller = ResolveCaller(invocation.caller.taskId, invocation.caller.pluginInstanceId);
    if (auto* failure = std::get_if<ExecutionOutcome>(&caller)) {
        return std::move(*failure);
    }
    std::lock_guard<bthread::Mutex> lock(m_impl->mutex);
    const auto found = m_impl->tasks.find(invocation.caller.taskId);
    if (found == m_impl->tasks.end() || found->second.IsClosed()) {
        return ExecutionOutcome::Failed(ExecutionCode::kCancelled, "父任务在准备转发期间关闭");
    }
    if (!invocation.caller.pluginInstanceId.empty() &&
        invocation.caller.pluginInstanceId != found->second.Target().instanceId) {
        return ExecutionOutcome::Failed(ExecutionCode::kInstanceMismatch, "子调用来源插件与父绑定不符");
    }
    if ((!invocation.controlInstanceId.empty() &&
         invocation.controlInstanceId != found->second.Metadata().binding.controlInstanceId) ||
        (!invocation.caller.nodeInstanceId.empty() && invocation.caller.nodeInstanceId != m_impl->nodeInstanceId)) {
        return ExecutionOutcome::Failed(ExecutionCode::kInstanceMismatch, "子调用父节点或所属控制代次不符");
    }
    invocation.request.deadline = std::min(invocation.request.deadline, found->second.Deadline());
    if (node_execution::TimePoint::clock::now() >= invocation.request.deadline) {
        return ExecutionOutcome::Failed(ExecutionCode::kTimeout, "子调用准备结束前父期限已到");
    }
    invocation.controlInstanceId = found->second.Metadata().binding.controlInstanceId;
    invocation.caller.nodeInstanceId = m_impl->nodeInstanceId;
    invocation.caller.pluginInstanceId = found->second.Target().instanceId;
    return std::nullopt;
}

std::optional<ExecutionOutcome> NodeExecutionService::ClaimExecution(
    const execution_contract::ExecutionReference& reference, node_execution::TimePoint& deadline
)
{
    const auto& taskId = reference.taskId;
    node_execution::RuntimeToken token;
    std::string control;
    {
        std::lock_guard<bthread::Mutex> lock(m_impl->mutex);
        const auto found = m_impl->tasks.find(taskId);
        if (m_impl->admission.State() != NodeExecutionState::kRunning || found == m_impl->tasks.end() ||
            found->second.IsClosed() || reference.nodeInstanceId != m_impl->nodeInstanceId ||
            reference.pluginInstanceId != found->second.Target().instanceId) {
            return ExecutionOutcome::Failed(ExecutionCode::kInstanceMismatch, "执行引用没有当前本机任务绑定");
        }
        token = {found->second.Target().rpcEndpoint, found->second.Target().instanceId};
        control = found->second.Metadata().binding.controlInstanceId;
    }
    if (!m_impl->controlInstanceId || control != m_impl->controlInstanceId() || !m_impl->plugins.IsCurrent(token)) {
        return ExecutionOutcome::Failed(ExecutionCode::kInstanceMismatch, "执行所属控制或插件实例代次已失效");
    }
    // 目录检查在锁外；领取与取消在同一账本同步边界竞争。
    std::lock_guard<bthread::Mutex> lock(m_impl->mutex);
    const auto current = m_impl->tasks.find(taskId);
    if (m_impl->admission.State() != NodeExecutionState::kRunning || current == m_impl->tasks.end() ||
        current->second.IsClosed() || current->second.ExecutionClaimed()) {
        return ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "执行任务已关闭或执行权已领取");
    }
    deadline = std::min(deadline, current->second.Deadline());
    if (node_execution::TimePoint::clock::now() >= deadline) {
        return ExecutionOutcome::Failed(ExecutionCode::kTimeout, "领取执行权前绑定期限已到");
    }
    if (!current->second.ClaimExecution()) {
        return ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "执行权已经被领取或作用域已关闭");
    }
    return std::nullopt;
}

execution_contract::ExecutionActivityResult NodeExecutionService::AcquireActivity(
    const execution_contract::ExecutionActivityRequest& request
)
{
    auto caller = ResolveCaller(request.execution.taskId, request.execution.pluginInstanceId);
    if (auto* failure = std::get_if<ExecutionOutcome>(&caller)) {
        return execution_contract::ExecutionActivityError{
            std::get<execution_contract::ExecutionFailure>(std::move(failure->value)), std::move(failure->message)
        };
    }
    return m_impl->UpdateActivity(request, Impl::ActivityAction::kAcquire);
}

execution_contract::ExecutionActivityResult NodeExecutionService::QueryActivity(
    const execution_contract::ExecutionActivityRequest& request
)
{
    auto result = m_impl->UpdateActivity(request, Impl::ActivityAction::kQuery);
    const auto* state = std::get_if<execution_contract::ExecutionActivityState>(&result);
    if (state && state->phase == execution_contract::ExecutionActivityPhase::kAcquired) {
        // 查询恢复也可能交付首次可用许可，必须复核准确父作用域仍允许进入业务。
        // 失效只拒绝恢复，不推导已授予的活动已经退出；收尾仍须明确 Release/Drained。
        auto caller = ResolveCaller(request.execution.taskId, request.execution.pluginInstanceId);
        if (auto* failure = std::get_if<ExecutionOutcome>(&caller)) {
            return execution_contract::ExecutionActivityError{
                std::get<execution_contract::ExecutionFailure>(std::move(failure->value)), std::move(failure->message)
            };
        }
    }
    return result;
}

execution_contract::ExecutionActivityResult NodeExecutionService::ReleaseActivity(
    const execution_contract::ExecutionActivityRequest& request
)
{
    return m_impl->UpdateActivity(request, Impl::ActivityAction::kRelease);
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
    if (found == m_impl->tasks.end() || found->second.Metadata().binding.taskId != taskId) {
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

NodeExecutionService::Task::Task(std::shared_ptr<Call> call)
    : m_call(std::move(call))
{
}
const node_execution::PluginTarget& NodeExecutionService::Task::Target() const noexcept
{
    return m_call->binding->target;
}
const execution_contract::ExecutionAssignment& NodeExecutionService::Task::Metadata() const noexcept
{
    return m_call->binding->assignment;
}
node_execution::TimePoint NodeExecutionService::Task::Deadline() const noexcept
{
    return m_call->binding->authorizationDeadline;
}
TaskStreamContract NodeExecutionService::Task::Contract() const
{
    const auto& metadata = Metadata();
    const auto& target = Target();
    const auto& capability = target.operation;
    TaskStreamContract contract;
    contract.request = {
        metadata.requestId, m_call->inputSize, capability.maxInputBytes, capability.maxResultBytes, Deadline()
    };
    contract.selection = metadata.selection;
    contract.inputEncoding = capability.operation.inputEncoding;
    contract.outputEncoding = capability.operation.outputEncoding;
    contract.pluginInstanceId = target.instanceId;
    return contract;
}
bool NodeExecutionService::Task::Begin()
{
    return m_call->Begin();
}
TaskReport NodeExecutionService::Task::ClassifyFailure(TaskReport report)
{
    const auto code = report.Code();
    if (code == ExecutionCode::kTransportFailure || code == ExecutionCode::kInstanceMismatch) {
        const auto owner = m_call->owner;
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
        m_call->owner->plugins.Remove({target.rpcEndpoint, target.instanceId}, reason);
        std::get<execution_contract::ExecutionFailure>(report.value).code = ExecutionCode::kUnavailable;
    }
    return report;
}

void NodeExecutionService::Task::Complete(TaskReport report)
{
    m_call->CompleteReport(std::move(report));
}
void NodeExecutionService::Task::RecordDelivery(TaskReport report)
{
    const auto owner = m_call->owner;
    const auto& metadata = Metadata();
    std::lock_guard<bthread::Mutex> lock(owner->mutex);
    const auto found = owner->tasks.find(metadata.binding.taskId);
    if (found == owner->tasks.end()) {
        return;
    }
    auto& record = found->second;
    if (!record.AcceptDeliveredReport(report)) {
        return;
    }
    owner->condition.notify_all();
}
std::variant<std::shared_ptr<NodeExecutionService::Task>, TaskReport> NodeExecutionService::PrepareTask(
    execution_contract::ExecutionAssignment metadata, std::size_t inputSize, node_execution::TimePoint deadline
)
{
    return m_impl->PrepareTask(std::move(metadata), inputSize, deadline);
}

bool NodeExecutionService::BeginDelivery(std::shared_ptr<Task> task, std::function<void()> cancelDelivery)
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
        found->second.Target().instanceId != target.instanceId ||
        node_execution::TimePoint::clock::now() >= found->second.Deadline()) {
        return false;
    }
    const bool deliveryStarted = task->Begin();
    if (!deliveryStarted) {
        return false;
    }
    found->second.BeginDelivery(task, std::move(cancelDelivery));
    return true;
}

std::optional<NodeExecutionService::TaskDeliveryState> NodeExecutionService::QueryDelivery(
    const std::string& taskId, const std::string& pluginInstanceId
) const
{
    std::lock_guard<bthread::Mutex> lock(m_impl->mutex);
    const auto found = m_impl->tasks.find(taskId);
    if (found == m_impl->tasks.end() || found->second.Target().instanceId != pluginInstanceId) {
        return std::nullopt;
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
        if (found == m_impl->tasks.end() || found->second.Target().instanceId != pluginInstanceId) {
            return false;
        }
        auto& record = found->second;
        const auto confirmation = record.ConfirmResultReport(confirmedReport);
        if (confirmation == Impl::LocalTask::ResultConfirmation::kRejected) {
            return false;
        }
        if (confirmation == Impl::LocalTask::ResultConfirmation::kAlreadyConfirmed) {
            return true;
        }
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

std::optional<execution_contract::ExecutionAssignment> NodeExecutionService::QueryTask(
    const std::string& taskId, const std::string& pluginInstanceId
) const
{
    std::lock_guard<bthread::Mutex> lock(m_impl->mutex);
    const auto found = m_impl->tasks.find(taskId);
    if (found == m_impl->tasks.end() || found->second.Target().instanceId != pluginInstanceId) {
        return std::nullopt;
    }
    return found->second.Metadata();
}

bool NodeExecutionService::OwnsExecutionReport(const std::string& taskId, const std::string& pluginInstanceId) const
{
    if (pluginInstanceId.empty()) {
        return false;
    }
    std::lock_guard<bthread::Mutex> lock(m_impl->mutex);
    const auto active = m_impl->tasks.find(taskId);
    if (active != m_impl->tasks.end() && active->second.Target().instanceId == pluginInstanceId) {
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
std::size_t NodeExecutionService::MaxActiveExecutionCount() const
{
    return m_impl->limits.maxActiveExecutions;
}
NodeTaskDeliverySnapshot NodeExecutionService::CaptureDeliverySnapshot() const
{
    std::lock_guard<bthread::Mutex> lock(m_impl->mutex);
    NodeTaskDeliverySnapshot snapshot;
    for (const auto& [id, record] : m_impl->tasks) {
        static_cast<void>(id);
        if (record.ExecutionClaimed()) {
            ++snapshot.executionClaimed;
        }
        if (const auto& activity = record.Activity()) {
            switch (activity->phase) {
                case execution_contract::ExecutionActivityPhase::kAcquired:
                    ++snapshot.activeExecutions;
                    break;
                case execution_contract::ExecutionActivityPhase::kWaiting:
                    ++snapshot.waitingForActivity;
                    break;
                case execution_contract::ExecutionActivityPhase::kReleased:
                    break;
            }
        }
        if (record.Delivery() == TaskDeliveryState::kResultReceived && record.DeliveredReport()) {
            ++snapshot.pendingConfirmations;
        }
        switch (record.Delivery()) {
            case TaskDeliveryState::kPrepared:
                ++snapshot.prepared;
                break;
            case TaskDeliveryState::kReceiving:
                ++snapshot.receiving;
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
