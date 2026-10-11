/** @file NodeExecutionService.cpp
 * @brief Worker 异步计算与请求生命周期准入
 */
#include "NodeExecutionService.h"

#include <chrono>
#include <condition_variable>
#include <exception>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <thread>
#include <unordered_map>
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

    struct Call
    {
        Call(Permit admitted, ExecutionDone completion)
            : permit(std::move(admitted))
            , done(std::move(completion))
        {
        }
        ~Call()
        {
            done = {};
            reservation.reset();
            if (taskId) {
                owner->DrainTransport(*taskId);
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
                completion = std::move(done);
            }
            if (!completion) {
                return;
            }
            if (taskId) {
                std::lock_guard<std::mutex> lock(owner->mutex);
                const auto found = owner->tasks.find(*taskId);
                if (found != owner->tasks.end() && found->second.taskId == *taskId) {
                    found->second.logicalClosed = true;
                    if (!found->second.terminalCode) {
                        found->second.terminalCode = result.Code();
                    }
                    if (result.WasNotStarted()) {
                        found->second.phase = execution_contract::ExecutionPhase::kDrained;
                    }
                }
            }
            try {
                completion(std::move(result));
            } catch (...) {
                ERRLOG("NodeExecutionService 完成通知发生异常");
            }
        }
        // 先清理上游捕获，再归还插件预留，最后归还 Permit；局部发起者也持有 Call，覆盖内联完成后的发起尾部。
        Permit permit;
        std::shared_ptr<Impl> owner;
        std::optional<std::string> taskId;
        std::shared_ptr<PluginReservation> reservation;
        ExecutionDone done;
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

    void ExecuteAsync(
        execution_contract::BoundExecution invocation, node_execution::TimePoint deadline, ExecutionDone done
    )
    {
        if (!done) {
            throw std::invalid_argument("计算完成函数不得为空");
        }
        auto permit = TryAcquire();
        if (!permit) {
            done(ExecutionOutcome::Rejected(ExecutionCode::kUnavailable, "Worker 未就绪或并发容量已满"));
            return;
        }
        std::shared_ptr<Call> call;
        try {
            call = std::make_shared<Call>(std::move(*permit), std::move(done));
            call->owner = shared_from_this();
            if (node_execution::TimePoint::clock::now() >= deadline) {
                call->Complete(ExecutionOutcome::Failed(ExecutionCode::kTimeout, "请求期限已到，尚未向插件发送"));
                return;
            }
            const auto selection = execution_contract::MakePluginSelection(invocation);
            auto reservation = plugins.ReserveTarget(
                selection, invocation.request.input.ByteSize(), invocation.maxResultBytes,
                invocation.binding.pluginInstanceId
            );
            if (!reservation) {
                call->Complete(ExecutionOutcome::Failed(ExecutionCode::kNotFound, "没有符合精确发布、合同和容量的插件")
                );
                return;
            }
            call->reservation = std::make_shared<PluginReservation>(std::move(*reservation));
            const auto& reserved = *call->reservation;
            const auto* operation =
                FindPluginOperation(reserved.Target().descriptor.operations, invocation.request.operation);
            if (!operation) {
                call->Complete(ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "执行操作或调用封装非法"));
                return;
            }
            if (invocation.binding.taskId.empty() && (operation->kind == PluginOperationKind::kWorkflow ||
                                                      operation->visibility == PluginOperationVisibility::kInternal)) {
                call->Complete(
                    ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "Workflow 或内部操作必须由控制节点授权")
                );
                return;
            }
            if (!invocation.binding.taskId.empty()) {
                const auto& taskId = invocation.binding.taskId;
                if (invocation.binding.nodeInstanceId != nodeInstanceId ||
                    invocation.binding.pluginInstanceId != reserved.Target().instanceId || !controlInstanceId ||
                    invocation.binding.controlInstanceId != controlInstanceId()) {
                    call->Complete(ExecutionOutcome::Failed(
                        ExecutionCode::kInstanceMismatch, "执行 taskId 与当前节点、插件或操作不符"
                    ));
                    return;
                }
                if (!authorize) {
                    call->Complete(ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "节点未装配控制执行授权"));
                    return;
                }
                execution_contract::ExecutionAuthorization authorization{
                    execution_contract::MakePluginSelection(invocation),
                    invocation.binding,
                    invocation.request.requestId,
                    invocation.remainingTimeoutMs,
                    invocation.maxResultBytes,
                    invocation.request.input.ByteSize(),
                    {}
                };
                if (auto failure = authorize(authorization)) {
                    call->Complete(std::move(*failure));
                    return;
                }
                deadline = std::min(
                    deadline, node_execution::TimePoint::clock::now() +
                                  std::chrono::milliseconds(authorization.remainingTimeoutMs)
                );
                // 控制确认是阻塞边界，随后再次核对当前代次和真实插件 token。
                if (invocation.binding.controlInstanceId != controlInstanceId() ||
                    !plugins.IsCurrent({reserved.Target().rpcEndpoint, reserved.Target().instanceId})) {
                    call->Complete(
                        ExecutionOutcome::Failed(ExecutionCode::kInstanceMismatch, "确认期间控制或插件代次已更换")
                    );
                    return;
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
                                             invocation.binding.controlInstanceId,
                                             invocation.binding.rootTaskId,
                                             operation->kind,
                                             {reserved.Target().rpcEndpoint, reserved.Target().instanceId},
                                             deadline,
                                             execution_contract::MakePluginSelection(invocation),
                                             invocation.request.requestId,
                                             invocation.request.input.ByteSize(),
                                             invocation.maxResultBytes
                                         }
                                     )
                                     .second;
                    if (registered) {
                        call->taskId = taskId;
                        auto& record = tasks.at(taskId);
                        record.reservation = call->reservation;
                        record.computeCredit = compute;
                        if (compute) {
                            ++computeInvocations;
                        }
                    }
                }
                if (!registered) {
                    call->Complete(ExecutionOutcome::Failed(ExecutionCode::kUnavailable, "执行 taskId 重复或节点已关闭")
                    );
                    return;
                }
            }
            call->executionSent = true;
            plugins.ExecuteAsync(reserved.Target(), std::move(invocation), deadline, [call](ExecutionOutcome outcome) {
                call->Complete(std::move(outcome));
            });
        } catch (const std::exception& error) {
            auto outcome =
                ExecutionOutcome::Failed(ExecutionCode::kInternal, "无法发起插件执行：" + std::string(error.what()));
            if (call) {
                call->Complete(std::move(outcome));
            } else {
                done(std::move(outcome));
            }
        }
    }

    void Close()
    {
        std::vector<std::pair<node_execution::RuntimeToken, std::string>> cancelling;
        {
            std::lock_guard<std::mutex> lock(mutex);
            admission.BeginStop();
            for (auto& [id, record] : tasks) {
                (void)id;
                record.logicalClosed = true;
                if (record.phase != execution_contract::ExecutionPhase::kDrained) {
                    record.stopReason = ExecutionCode::kStopping;
                    cancelling.emplace_back(record.token, record.taskId);
                }
            }
        }
        for (const auto& [token, taskId] : cancelling) {
            RequestCancellation(token, taskId, ExecutionCode::kStopping);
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
        std::unique_lock<std::mutex> lock(mutex);
        const bool clean = condition.wait_until(lock, deadline, [this] {
            // 已确认任务也可能有较早查询仍借用端口，Join 前必须等工作线程的真实尾部。
            return admission.IsDrained() && (!report || tasks.empty()) &&
                   std::all_of(tasks.begin(), tasks.end(), [](const auto& entry) { return entry.second.IsDrained(); });
        });
        if (!clean) {
            return false;
        }
        monitorStopped = true;
        condition.notify_all();
        lock.unlock();
        if (monitor.joinable()) {
            monitor.join();
        }
        if (clean) {
            lock.lock();
            admission.FinishStop();
        }
        return clean;
    }

    PluginService& plugins;
    struct LocalTask
    {
        std::string taskId;
        std::string controlInstanceId;
        std::string rootTaskId;
        PluginOperationKind kind = PluginOperationKind::kCompute;
        node_execution::RuntimeToken token;
        node_execution::TimePoint deadline;
        PluginSelection selection;
        std::string requestId;
        std::size_t inputBytes;
        std::size_t maxResultBytes;
        bool executionClaimed = false;
        bool pluginReportedExit = false;
        bool reportAcknowledged = false;
        bool logicalClosed = false;
        bool transportDrained = false;
        bool computeCredit = false;
        execution_contract::ExecutionPhase phase = execution_contract::ExecutionPhase::kAccepted;
        std::optional<ExecutionCode> terminalCode = std::nullopt;
        std::optional<ExecutionCode> stopReason = std::nullopt;
        std::optional<execution_contract::ExecutionProgress> progress = std::nullopt;
        std::shared_ptr<PluginReservation> reservation{};
        node_execution::TimePoint lastChecked = node_execution::TimePoint::min();

        void Observe(const execution_contract::ExecutionState& observed)
        {
            phase = std::max(phase, observed.phase);
            if (!terminalCode) {
                terminalCode = observed.terminalCode;
            }
            if (observed.progress && execution_contract::IsNewerProgressRevision(*observed.progress, progress)) {
                progress = observed.progress;
            }
        }

        void RecordPluginReport() { pluginReportedExit = true; }
        void RecordReportAcknowledged() { reportAcknowledged = true; }
        bool CanDiscard() const
        {
            return IsDrained() && reportAcknowledged && (!executionClaimed || pluginReportedExit);
        }
        bool NeedsObservation() const { return !IsDrained() || !reportAcknowledged; }

        bool IsDrained() const { return phase == execution_contract::ExecutionPhase::kDrained && transportDrained; }

        execution_contract::ExecutionState State() const
        {
            auto visiblePhase = phase;
            if (phase == execution_contract::ExecutionPhase::kDrained && !transportDrained) {
                visiblePhase = execution_contract::ExecutionPhase::kReturned;
            }
            return {taskId, visiblePhase, terminalCode, stopReason, progress};
        }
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
        if (!record.IsDrained()) {
            return {};
        }
        if (record.computeCredit) {
            --computeInvocations;
            record.computeCredit = false;
        }
        return std::move(record.reservation);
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
                record.transportDrained = true;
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
    void PollExecution(const LocalTask& record)
    {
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

    void Monitor() noexcept
    {
        while (true) {
            try {
                std::vector<LocalTask> pending;
                {
                    std::lock_guard<std::mutex> lock(mutex);
                    if (monitorStopped) {
                        return;
                    }
                    const auto now = node_execution::TimePoint::clock::now();
                    std::vector<LocalTask*> candidates;
                    for (auto& [id, record] : tasks) {
                        (void)id;
                        if (record.NeedsObservation() && record.lastChecked + std::chrono::milliseconds(20) <= now) {
                            candidates.push_back(&record);
                        }
                    }
                    const auto count = std::min<std::size_t>(64, candidates.size());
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
                        candidates[index]->lastChecked = now;
                        pending.push_back(*candidates[index]);
                        pending.back().reservation.reset();
                    }
                }
                for (const auto& record : pending) {
                    PollExecution(record);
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
    std::thread monitor;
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
        if (m_impl->monitor.joinable()) {
            m_impl->monitor.join();
        }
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
            found->second.logicalClosed || found->second.stopReason ||
            found->second.kind != PluginOperationKind::kWorkflow ||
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
    if (invocation.callerTaskId.empty()) {
        return ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "缺少父任务");
    }
    if (auto failure = ValidateCaller(invocation.callerTaskId, invocation.requesterInstanceId)) {
        return failure;
    }
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    const auto found = m_impl->tasks.find(invocation.callerTaskId);
    if (found == m_impl->tasks.end() || found->second.logicalClosed || found->second.stopReason) {
        return ExecutionOutcome::Failed(ExecutionCode::kCancelled, "父任务在准备转发期间关闭");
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
            found->second.taskId != taskId || found->second.logicalClosed || found->second.stopReason) {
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
        current->second.taskId != taskId || current->second.logicalClosed || current->second.stopReason ||
        current->second.executionClaimed) {
        return ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "执行 taskId 已关闭或执行权已领取");
    }
    const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
        binding.deadline - node_execution::TimePoint::clock::now()
    );
    if (remaining.count() <= 0) {
        return ExecutionOutcome::Failed(ExecutionCode::kTimeout, "领取执行权前绑定期限已到");
    }
    metadata.remainingTimeoutMs = std::min(metadata.remainingTimeoutMs, static_cast<std::uint64_t>(remaining.count()));
    current->second.executionClaimed = true;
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
            m_impl->monitor = std::thread([impl = m_impl] { impl->Monitor(); });
        } catch (...) {
            m_impl->admission.BeginStop();
            m_impl->monitorStopped = true;
            m_impl->condition.notify_all();
            lock.unlock();
            if (m_impl->monitor.joinable()) {
                m_impl->monitor.join();
            }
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
        if (record.phase == execution_contract::ExecutionPhase::kDrained) {
            return true;
        }
        if (!record.stopReason) {
            record.stopReason = reason;
        }
        record.logicalClosed = true;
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
