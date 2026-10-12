/** @file NodeExecutionService.cpp
 * @brief Worker 异步计算与请求生命周期准入
 */
#include "NodeExecutionService.h"

#include <array>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <exception>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include <nlohmann/json.hpp>

#include "ExecutionAdmission.h"
#include "ExecutionTypes.h"
#include "infra/log/Log.h"

namespace dcp {
using execution_contract::ExecutionCode;
using execution_contract::ExecutionDone;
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
                std::lock_guard<std::mutex> lock(m_service->mutex);
                m_service->admission.Release();
                m_service->condition.notify_all();
            }
        }

    private:
        std::shared_ptr<Impl> m_service;
    };

    using Completion = std::variant<ExecutionDone, TaskReportDone>;

    struct Call
    {
        Call(Permit admitted, Completion completion)
            : permit(std::move(admitted))
            , done(std::move(completion))
        {
        }
        ~Call()
        {
            if (!executionSent && std::holds_alternative<TaskReportDone>(done)) {
                CompleteReport(
                    {execution_contract::ExecutionFailure{
                         ExecutionCode::kNotDispatched, {}, std::nullopt, execution_contract::ExecutionFact::kNotStarted
                     },
                     "中转准备后未派发"}
                );
            }
            std::visit([](auto& callback) { callback = {}; }, done);
            reservation.reset();
            if (taskId) {
                owner->DrainTransport(*taskId);
            }
        }
        void Reject(ExecutionOutcome failure)
        {
            if (std::holds_alternative<ExecutionDone>(done)) {
                Complete(std::move(failure));
            } else {
                if (!failure.ExecutionMayContinue()) {
                    failure.ConfirmNotStarted();
                }
                CompleteReport(
                    {std::get<execution_contract::ExecutionFailure>(std::move(failure.value)),
                     std::move(failure.message)}
                );
            }
        }
        void Complete(ExecutionOutcome result)
        {
            if (!executionSent && !result.IsSucceeded() && !result.ExecutionMayContinue()) {
                result.ConfirmNotStarted();
            }
            ExecutionDone completion;
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (auto* legacy = std::get_if<ExecutionDone>(&done)) {
                    completion = std::move(*legacy);
                }
            }
            if (!completion) {
                return;
            }
            if (taskId) {
                std::lock_guard<std::mutex> lock(owner->mutex);
                const auto found = owner->tasks.find(*taskId);
                if (found != owner->tasks.end() && found->second.taskId == *taskId) {
                    found->second.Complete(result);
                }
            }
            try {
                completion(std::move(result));
            } catch (...) {
                ERRLOG("NodeExecutionService 完成通知发生异常");
            }
        }
        void CompleteReport(TaskReport report)
        {
            TaskReportDone completion;
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (auto* native = std::get_if<TaskReportDone>(&done)) {
                    completion = std::move(*native);
                }
            }
            if (!completion) {
                return;
            }
            if (taskId) {
                std::lock_guard<std::mutex> lock(owner->mutex);
                const auto found = owner->tasks.find(*taskId);
                if (found != owner->tasks.end()) {
                    found->second.Complete(report.Code(), report.WasNotStarted());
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
            std::lock_guard<std::mutex> lock(mutex);
            if (executionSent || !std::visit([](const auto& callback) { return bool(callback); }, done)) {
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
        Completion done;
        execution_contract::ExecutionAuthorization metadata;
        node_execution::TimePoint deadline;
        std::mutex mutex;
        bool executionSent = false;
    };

    Impl(NodeExecutionOptions options, PluginService& service)
        : plugins(service)
        , admission(options.maxTasks)
        , limits(options)
    {
    }

    std::optional<Permit> TryAcquire()
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (!admission.TryAcquire()) {
            return std::nullopt;
        }
        return std::optional<Permit>(std::in_place, shared_from_this());
    }

    static void DeliverFailure(Completion& done, ExecutionOutcome outcome)
    {
        if (auto* legacy = std::get_if<ExecutionDone>(&done)) {
            if (*legacy) {
                (*legacy)(std::move(outcome));
            }
        } else if (auto& native = std::get<TaskReportDone>(done); native) {
            native(
                {std::get<execution_contract::ExecutionFailure>(std::move(outcome.value)), std::move(outcome.message)}
            );
        }
    }
    void ExecuteAsync(
        execution_contract::BoundExecution invocation, node_execution::TimePoint deadline, ExecutionDone done
    )
    {
        execution_contract::ExecutionAuthorization metadata{
            execution_contract::MakePluginSelection(invocation),
            invocation.binding,
            invocation.request.requestId,
            invocation.remainingTimeoutMs,
            invocation.maxResultBytes,
            invocation.request.input.ByteSize(),
            invocation.requesterInstanceId
        };
        auto call = PrepareExecution(std::move(metadata), deadline, std::move(done));
        if (!call) {
            return;
        }
        try {
            call->Begin();
            plugins.ExecuteAsync(
                call->reservation->Target(), std::move(invocation), call->deadline,
                [call](ExecutionOutcome outcome) { call->Complete(std::move(outcome)); }
            );
        } catch (const std::exception& error) {
            call->Complete(
                ExecutionOutcome::Failed(ExecutionCode::kInternal, "无法发起插件执行：" + std::string(error.what()))
            );
        }
    }

    std::shared_ptr<Call> PrepareExecution(
        execution_contract::ExecutionAuthorization metadata, node_execution::TimePoint deadline, Completion done
    )
    {
        if (!std::visit([](const auto& callback) { return bool(callback); }, done)) {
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
                selection, metadata.inputBytes, metadata.maxResultBytes, metadata.binding.pluginInstanceId
            );
            if (!reservation) {
                call->Reject(ExecutionOutcome::Failed(ExecutionCode::kNotFound, "没有符合精确发布、合同和容量的插件"));
                return {};
            }
            call->reservation = std::make_shared<PluginReservation>(std::move(*reservation));
            const auto& reserved = *call->reservation;
            const auto* operation =
                FindPluginOperation(reserved.Target().descriptor.operations, metadata.selection.operation);
            if (!operation) {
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
                    deadline, authorizationStarted + std::chrono::milliseconds(authorization.remainingTimeoutMs)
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
                    std::lock_guard<std::mutex> lock(mutex);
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
                                             metadata.inputBytes,
                                             metadata.maxResultBytes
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
            metadata.remainingTimeoutMs = static_cast<std::uint64_t>(std::max<std::int64_t>(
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
        std::lock_guard<std::mutex> lock(mutex);
        admission.BeginStop();
        for (auto& [id, record] : tasks) {
            static_cast<void>(id);
            record.RequestCancel(ExecutionCode::kStopping);
        }
        condition.notify_all();
    }

    bool Stop(node_execution::TimePoint deadline)
    {
        std::lock_guard<std::mutex> stopLock(stopMutex);
        if (!stopDeadline) {
            stopDeadline = deadline;
        }
        deadline = std::min(deadline, *stopDeadline);
        Close();
        std::unique_lock<std::mutex> lock(mutex);
        const bool clean = condition.wait_until(lock, deadline, [this] {
            // 已确认任务也可能有较早查询仍借用端口，Join 前必须等工作线程的真实尾部。
            return admission.IsDrained() && observingPlugins.empty() && (!report || tasks.empty()) &&
                   std::all_of(tasks.begin(), tasks.end(), [](const auto& entry) { return entry.second.IsDrained(); });
        });
        if (!clean) {
            return false;
        }
        monitorStopped = true;
        condition.notify_all();
        lock.unlock();
        JoinObservers();
        if (clean) {
            lock.lock();
            observations.clear();
            observingPlugins.clear();
            admission.FinishStop();
        }
        return clean;
    }

    PluginService& plugins;
    struct ExecutionObservation
    {
        std::string taskId;
        node_execution::RuntimeToken token;
        execution_contract::ExecutionPhase phase;
        std::optional<ExecutionCode> stopReason;
    };
    struct LocalTask
    {
        LocalTask() = default;
        LocalTask(
            std::string id, std::string control, std::string root, PluginOperationKind operationKind,
            node_execution::RuntimeToken plugin, node_execution::TimePoint expiry, PluginSelection selected,
            std::string request, std::size_t bytes, std::size_t resultBytes
        )
            : taskId(std::move(id))
            , controlInstanceId(std::move(control))
            , rootTaskId(std::move(root))
            , kind(operationKind)
            , token(std::move(plugin))
            , deadline(expiry)
            , selection(std::move(selected))
            , requestId(std::move(request))
            , inputBytes(bytes)
            , maxResultBytes(resultBytes)
        {
        }
        void RetainReservation(std::shared_ptr<PluginReservation> reservation, bool compute)
        {
            m_reservation = std::move(reservation);
            m_computeCredit = compute;
        }
        void Complete(const ExecutionOutcome& result) { Complete(result.Code(), result.WasNotStarted()); }
        void Complete(ExecutionCode code, bool wasNotStarted)
        {
            m_logicalClosed = true;
            if (!m_terminalCode) {
                m_terminalCode = code;
            }
            if (wasNotStarted) {
                m_phase = execution_contract::ExecutionPhase::kDrained;
            }
        }
        void RequestCancel(ExecutionCode reason)
        {
            m_logicalClosed = true;
            if (m_phase != execution_contract::ExecutionPhase::kDrained && !m_stopReason) {
                m_stopReason = reason;
            }
        }
        bool ClaimExecution()
        {
            if (m_executionClaimed || m_logicalClosed || m_stopReason) {
                return false;
            }
            m_executionClaimed = true;
            return true;
        }
        bool IsClosed() const { return m_logicalClosed || m_stopReason.has_value(); }
        bool ExecutionClaimed() const { return m_executionClaimed; }
        void RecordPluginReport() { m_pluginReportedExit = true; }
        void RecordReportAcknowledged() { m_reportAcknowledged = true; }
        bool CanDiscard() const
        {
            return IsDrained() && m_reportAcknowledged && (!m_executionClaimed || m_pluginReportedExit);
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
        ExecutionObservation Observation() const { return {taskId, token, m_phase, m_stopReason}; }

        std::string taskId;
        std::string controlInstanceId;
        std::string rootTaskId;
        PluginOperationKind kind = PluginOperationKind::kCompute;
        node_execution::RuntimeToken token;
        node_execution::TimePoint deadline;
        PluginSelection selection;
        std::string requestId;
        std::size_t inputBytes = 0;
        std::size_t maxResultBytes = 0;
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
    };
    void PublishState(const execution_contract::ExecutionState& state) noexcept
    {
        std::string expectedControlInstanceId;
        {
            std::lock_guard<std::mutex> lock(mutex);
            const auto found = tasks.find(state.taskId);
            if (found == tasks.end()) {
                return;
            }
            expectedControlInstanceId = found->second.controlInstanceId;
        }
        bool acknowledged = false;
        try {
            acknowledged = report && report(state, expectedControlInstanceId);
        } catch (...) {
            WARNLOG("执行状态报告失败，保留准确事实等待重试");
        }
        if (state.phase == execution_contract::ExecutionPhase::kDrained) {
            std::lock_guard<std::mutex> lock(mutex);
            const auto current = tasks.find(state.taskId);
            if (current != tasks.end() && current->second.taskId == state.taskId && current->second.IsDrained()) {
                if (acknowledged) {
                    current->second.RecordReportAcknowledged();
                }
                // 查询可能先于插件主动报告取得 Drained；保留已接管事实，确认迟到的报告后再删除。
                if (current->second.CanDiscard()) {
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

    bool ObserveExecution(
        const execution_contract::ExecutionState& observed, const std::string* reporterInstanceId = nullptr
    )
    {
        std::shared_ptr<PluginReservation> releasing;
        execution_contract::ExecutionState visible;
        {
            std::lock_guard<std::mutex> lock(mutex);
            const auto found = tasks.find(observed.taskId);
            if (found == tasks.end() || found->second.taskId != observed.taskId) {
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
            visible = record.State();
            condition.notify_all();
        }
        releasing.reset();
        PublishState(visible);
        return true;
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
                std::lock_guard<std::mutex> lock(mutex);
                const auto found = tasks.find(taskId);
                if (found == tasks.end() || found->second.taskId != taskId) {
                    return;
                }
                auto& record = found->second;
                record.RecordTransportDrain();
                releasing = ReleaseDrainedResources(record);
                state = record.State();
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
            std::lock_guard<std::mutex> lock(mutex);
            const auto current = tasks.find(record.taskId);
            if (monitorStopped || current == tasks.end() ||
                current->second.token.instanceId != record.token.instanceId) {
                return;
            }
        }
        if (record.stopReason && record.phase != execution_contract::ExecutionPhase::kDrained) {
            RequestCancellation(record.token, record.taskId, *record.stopReason);
        }
        if (record.phase != execution_contract::ExecutionPhase::kDrained && query && plugins.IsCurrent(record.token)) {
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
            std::lock_guard<std::mutex> lock(mutex);
            const auto found = tasks.find(record.taskId);
            if (found != tasks.end() && found->second.taskId == record.taskId) {
                currentState = found->second.State();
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
                std::unique_lock<std::mutex> lock(mutex);
                condition.wait(lock, [this] { return monitorStopped || !observations.empty(); });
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
            std::lock_guard<std::mutex> lock(mutex);
            observingPlugins.erase(observation.token.instanceId);
            condition.notify_all();
        }
    }

    void Monitor() noexcept
    {
        while (true) {
            try {
                {
                    std::lock_guard<std::mutex> lock(mutex);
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
            std::unique_lock<std::mutex> lock(mutex);
            if (monitorStopped) {
                return;
            }
            condition.wait_for(lock, std::chrono::milliseconds(10));
        }
    }
    std::string nodeInstanceId;
    std::function<std::string()> controlInstanceId;
    execution_contract::TaskExecutionAuthorizer authorize;
    std::unordered_map<std::string, LocalTask> tasks;
    mutable std::mutex mutex;
    std::condition_variable condition;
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
    bool monitorStopped = false;
    std::mutex stopMutex;
    std::optional<node_execution::TimePoint> stopDeadline;
};

NodeExecutionService::NodeExecutionService(NodeExecutionOptions options, PluginService& plugins)
    : m_impl(std::make_shared<Impl>(std::move(options), plugins))
{
}
NodeExecutionService::~NodeExecutionService()
{
    if (!Stop()) {
        {
            std::lock_guard<std::mutex> lock(m_impl->mutex);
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
    std::lock_guard<std::mutex> lock(m_impl->mutex);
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
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        const auto found = m_impl->tasks.find(taskId);
        if (m_impl->admission.State() != NodeExecutionState::kRunning || found == m_impl->tasks.end() ||
            found->second.IsClosed() || found->second.kind != PluginOperationKind::kWorkflow ||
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
    std::lock_guard<std::mutex> lock(m_impl->mutex);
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
    if (invocation.call.remainingTimeoutMs != 0) {
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
                                   found->second.deadline - node_execution::TimePoint::clock::now()
        )
                                   .count();
        if (remaining <= 0) {
            return ExecutionOutcome::Failed(ExecutionCode::kTimeout, "子调用准备结束前父期限已到");
        }
        invocation.call.remainingTimeoutMs =
            std::min(invocation.call.remainingTimeoutMs, static_cast<std::uint64_t>(remaining));
    }
    invocation.expectedControlInstanceId = found->second.controlInstanceId;
    invocation.expectedNodeInstanceId = m_impl->nodeInstanceId;
    invocation.callerPluginInstanceId = found->second.token.instanceId;
    invocation.requesterInstanceId = m_impl->nodeInstanceId;
    return std::nullopt;
}

std::optional<ExecutionOutcome> NodeExecutionService::AuthorizeExecution(
    execution_contract::ExecutionAuthorization& metadata
)
{
    if (metadata.binding.taskId.empty()) {
        return ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "插件执行缺少唯一控制 taskId");
    }
    const auto& taskId = metadata.binding.taskId;
    Impl::LocalTask binding;
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        const auto found = m_impl->tasks.find(taskId);
        if (m_impl->admission.State() != NodeExecutionState::kRunning || found == m_impl->tasks.end() ||
            found->second.taskId != taskId || found->second.IsClosed()) {
            return ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "插件执行 taskId 没有本机控制登记");
        }
        binding = found->second;
    }
    const auto selected = metadata.selection;
    if (selected != binding.selection || metadata.requestId != binding.requestId ||
        metadata.inputBytes != binding.inputBytes || metadata.maxResultBytes > binding.maxResultBytes ||
        metadata.binding.rootTaskId != binding.rootTaskId ||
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
    std::lock_guard<std::mutex> lock(m_impl->mutex);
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
    metadata.remainingTimeoutMs = std::min(metadata.remainingTimeoutMs, static_cast<std::uint64_t>(remaining.count()));
    if (!current->second.ClaimExecution()) {
        return ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "执行权已经被领取或作用域已关闭");
    }
    return std::nullopt;
}

bool NodeExecutionService::Start()
{
    std::lock_guard<std::mutex> stopLock(m_impl->stopMutex);
    std::unique_lock<std::mutex> lock(m_impl->mutex);
    if (!m_impl->admission.Start()) {
        return false;
    }
    m_impl->stopDeadline.reset();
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
    std::lock_guard<std::mutex> lock(m_impl->mutex);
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
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    const auto found = m_impl->tasks.find(taskId);
    if (found == m_impl->tasks.end() || found->second.taskId != taskId) {
        return std::nullopt;
    }
    return found->second.State();
}

std::vector<execution_contract::ExecutionState> NodeExecutionService::ExecutionStates() const
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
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
    node_execution::RuntimeToken token;
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        const auto found = m_impl->tasks.find(taskId);
        if (found == m_impl->tasks.end() || found->second.taskId != taskId) {
            return false;
        }
        auto& record = found->second;
        if (record.Phase() == execution_contract::ExecutionPhase::kDrained) {
            return true;
        }
        record.RequestCancel(reason);
        token = record.token;
    }
    m_impl->RequestCancellation(token, taskId, reason);
    return true;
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

void NodeExecutionService::ExecuteAsync(
    execution_contract::BoundExecution invocation, node_execution::TimePoint deadline, ExecutionDone done
)
{
    const auto impl = m_impl;
    impl->ExecuteAsync(std::move(invocation), deadline, std::move(done));
}

NodeExecutionState NodeExecutionService::GetState() const
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    return m_impl->admission.State();
}
std::size_t NodeExecutionService::ActiveTaskCount() const
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    return m_impl->admission.ActiveCount();
}
std::size_t NodeExecutionService::MaxTaskCount() const
{
    return m_impl->admission.Capacity();
}
}  // namespace dcp
